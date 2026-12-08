# Feature roadmap

Status of every feature and what is verified on hardware, checked against the code and the hardware notes on
2026-11-08. Protocol facts: `FASTCHARGE_PROTOCOLS.md`. Ideas: `agents/FEATURE_PROTOTYPES.md`. How to test each row on
the device: `HW_TEST_PROCEDURES.md`. Charger behaviour evidence: `CHARGER_QUIRKS.md`.

Two separate questions per row:

- **Status**: `done` = merged and built by `make gate`; `partial` = some of it; `planned`; `blocked: reason`.
- **Hardware**: `verified` = seen working on a real K2 with a real partner device (log lines or a screenshot exist,
  see `build/smoke/<hash>/` and the commit messages); `not verified` = code and host tests exist but nobody has
  watched it work on the device; `n/a` = pure host or build feature. A host test passing is not hardware
  verification.

Risk marks: **HV** = can raise or hold a voltage above 5 V; **FLASH** = writes flash outside the application region;
**PASSIVE** = cannot affect the link.

Everything is C++23; there are no C files left in `src/` (TinyUSB and lwIP under `third_party/` are C).

## Verified on hardware

- **Attached e-marker CC-cycle & comeback-reboot fallback (`IntentKind::EmarkerRead`)** (2026-12-07, `k2/integ`, HW `1.4.1-8-7aff86f2-dirty` on Baseus 140W `2717:0000` + `CONVPOWER` `315C:0000` 240W EPR cable, backup `runs/k2-backup-20261207T005400Z`). When `Action::EmarkerScan` runs while attached to a source whose VCONN is off and direct `VCONN` gets no `GoodCRC`, `rescan::emarker_cycle()` (`src/core/rescan.cpp`) writes `IntentKind::EmarkerRead` (if `Rd` is boot-pinned) and opens CC for `300 real ms` (`fusb302::cc_open(300)` using `systick::millis()` instead of `delay_ms()` which ran ~1.58 s), because Baseus 140W ignored both `rd_glitch` (up to `150 ms`) and `cc_open(50)` (`VBUS` flat at `5000 mV`) while `cc_open(300)` cleanly dropped `VBUS` to `0 mV` (`63590 -> 63909 ms`), re-attached (`64213 ms`), and decoded `SOP'` (`64336 ms`: **`CONVPOWER` (`315C:0000`) `50 V 5 A 240 W` `USB4 Gen3 (40G)`**, `valid=True`, preserving `EPR=140W`). For self-powered boots where the charger cuts VBUS to `0 V` and waits for `+`, `rdcomeback::begin()` (`src/core/rd_comeback.cpp`) also consumes a saved `IntentKind::EmarkerRead` marker on a cold key-mode (`Mode::Plus`) boot and `bootpd::late()` (`src/core/boot_pd.cpp`) calls `fusb302::arm_attach_sniff()`, landing on Connection → Cable (`Ui::land_emarker_read()`). (Self-powered VBUS-only HW check on Baseus 140W + CONVPOWER cable, 131cff7b: cc_open(300) cuts VBUS to 0 V without auto-reboot since K2 has no unpowered Rd; pressing + consumes IntentKind::EmarkerRead, arms attach-sniff, and decodes the cable cleanly.)

- **Standalone VCONN rail boost (`PB15` high + `PC14`/`PC15` analog float) & `0x65` Orientation-A revert** (2026-12-06, `k2/integ`, HW `1.4.1-5-ce80364f-dirty`, backup `runs/k2-backup-20261206T202928Z`). Reverted the `0x65` (`PU_EN1 | PDWN1`, `HOST_CUR=180uA`) Orientation-A bias experiment (`emk_attached.hpp`, `pd_phy.hpp`, `test_emk_attached.cpp`, `test_fusb302_scan.cpp`). In `read_emarker_impl()` (`src/drivers/fusb302_cold.cpp`), standalone (`!plan.attached`) VCONN scans now drive `PB15` HIGH (`OutPp50`) and float `PC14`/`PC15` (`Mode::Analog`) so the 3.3 V push-pull drivers do not clamp the CC switch gates, restoring `PB15 = Analog` and `PC14`/`PC15 = OutPp50` afterward. Verified on HW: raised measured VCONN by `+405 mV` (`VCONN_CC2` `2.64 V -> 3.04 V` (`cc2_raw=3775`), `VCONN_CC1` `2.87 V -> 3.28 V` (`cc1_raw=4067`)). Note: several `Ra`-on-`CC2` cables (including a cable verified working on the original firmware (6.0) in the bottom port + HID) still return `SOP' RETRYFAIL` on standalone reads — tracked under `## Current bugs`.

- **`wake_sniff_emarker()` fast bailout on floating CC2 bias & unpowered `INJOINIC` 240W EPR probe** (2026-12-06, `k2/integ`, HW `1.4.1-3-423a0944-dirty`, backup `runs/k2-backup-20261206T164543Z`). Added `emk_attached::kWakeRpConfirmMs = 100` in `wake_sniff_emarker()` (`src/drivers/fusb302_cold.cpp`): when `STATUS0.BC_LVL == 0` under `Rd` for `100 ms`, `wake-sniff` logs `[EMK] wake-sniff: no Rp under Rd on CC<n>, falling back` and exits early instead of stalling `700 ms` on the K2's ~1.68 V `CC2` PLUS-key bias. Hardware-tested on the standalone unpowered `INJOINIC` 240W EPR (`2E87:0000`) cable: (a) unflipped (`CC2 = 1657..1680 mV`, `BC_LVL = 0`), `wake-sniff` bailed out in `102 ms` (`31160 -> 31262 ms`) and fell back cleanly to the 2-orientation VCONN scan; (b) flipped (`idle CC2 = 0 mV`, `pull-down probe: verdict=cc2` at `2641 -> 2681 mV` `pc=0` / `2762 -> 2816 mV` `pc=6`), all three tested VCONN scan configurations (`PC13=0 / 0x25`, `PC13=1 / 0x24`, `PC13=0 / 0x24`) returned `SOP' RETRYFAIL (no GoodCRC)`, confirming this chip exhibits `cable-chip-silent-alone` on the K2's ~2.64–2.81 V VCONN rail and requires a USB-C source (via `wake-sniff` or attach-sniff) to answer.

- **Passive `Rd`-wake SOP' sniff for sleeping sources (`wake_sniff_emarker`)** (2026-12-06, `k2/integ`, HW `1.4.1-2-aa3f530c-dirty` on PC USB-C port + INJOINIC 240W EPR `2E87:0000` cable, backup `runs/k2-backup-20261206T154529Z`). When `read_emarker_impl` runs with `!plan.attached` (`VBUS = 0`) and `emk_attached::wake_rp_line()` sees a sleeping/waiting source's `Rp` on `CC1` or `CC2`, `wake_sniff_emarker()` asserts single-line `Rd` on that CC line with `Auto-CRC = OFF` and `CONTROL1 = 0x67` (`ENSOP1 | ENSOP2`) for up to `700 ms` (`kWakeSniffMs`) so the source wakes, powers `VCONN`, and asks the cable `SOP' Discover Identity`, falling back to the 2-orientation VCONN scan only on timeout. Verified on HW without pressing `+`: `action emarker` decoded `2E87:0000 INJOINIC` (`50 V 5 A 240 W EPR`) in `313 ms` (`[EMK] wake-sniff: cable answered on CC2 after 313 ms`).

- **E-marker attach-sniff window, PC13/Ra scan fix, attached `EmarkerMode`, & Link SPR cap** (2026-12-06, `k2/integ` `438db0a4`, HW `1.4.1-0-4abeaf51-dirty` on Baseus 140W `2717:0000` + DEREN 20V 5A `24CE:CC20` cable, backup `runs/k2-backup-20261206T134520Z`). (1) `pd_ccmode.hpp` / `fusb302_cold.cpp` / `fusb302.cpp`: added a 95 ms pre-caps SOP' attach-sniff window (`attach_sniff_hold_crc`) on non-spoof attaches (`pin_rd == 0`, `!reread`, `!spoof`), keeping `Auto-CRC = OFF` and `CONTROL1 = 0x67` (`ENSOP1 = 1`) until the cable's `SOP' Discover Identity ACK` or `Source_Capabilities` arrives, then enabling `Auto-CRC` immediately. (2) `emk_attached.hpp`: kept `PC13` low (`false`) during all VCONN/SOP' scans (cable-alone and attached-on-CC2) so the ~1 kΩ `Ra` pull-down on `CC1` no longer loads BMC/VCONN lines. (3) `pd_emarker_plan.hpp` / `ui.cpp`: `emarker_mode()` selects `EmarkerMode::Vconn` when K2 owns `Rd` and `!inline`, keeping `Sniff` for inline/passive. (4) `ui_connection_page.cpp`: `charger_hero_mw()` caps the Charger headline to SPR when a live non-EPR cable is read (no EPR spoof). Verified on HW: (a) **With DEREN 20V 5A cable**: `pd attach 5000` automatically decoded `DEREN 20V 5A 100W` (`24CE:CC20`) at `t+71 ms` before `Source_Capabilities` (`t+81 ms`), Link displays `105W PD3.1 [EPR] [PPS]`, Home displays `21V5A / 20V 5A`, and `ct_start.py --level medium` passed **`35 pass, 0 fail, 14 skip`** (`cable 20 V/5 A`, `PD 5-20V`, `PPS`, `Xiaomi: auth ✓`, `UFCS`, `QC2/QC3`, `EPR skipped: physical cable limit`). (b) **Direct connection with EPR spoof**: `action epr-read` answered `SOP'` (`requests=1 replies=1`), unlocked `20V 5A` + `PPS 5-21V 5A` + `140W PD3.1 [EPR] [PPS]` (`asked 1, limited 0`), and `ct_start.py --level medium --cable builtin:1` passed **`23 pass, 0 fail, 29 skip`** (`PD 5-20V`, `EPR 28V 5A` at `27.93 V`, `PPS`, `AVS 15-28V 5A`, `Xiaomi: auth ✓`). Note: cable-alone VCONN read (`emarker`) on this cable while plugged into an asleep charger still fails (`RETRYFAIL`, ~2.62 V VCONN under Ra/charger load).

- **Ripple DMA speedup, full-width toast band, ST7789 `CASET`/`RASET` caching & opaque `Menu::PdTrigger`** (2026-12-06, `k2/integ` `c99aa30a` + `2e328fad`, HW `1.4.0-5-2e328fad` on Baseus 140W `2717:0000`, backup `runs/k2-backup-20261206T014719Z`, SPI3 kept at 30 MHz `DIV4`). (1) `RipplePage` (`c99aa30a`): single-burst 388 B column blit + partial-Y dirty span + 20 Hz (`kRefreshMs = 50`). (2) `ui_widgets` (`2e328fad`): fixed full-width edge-to-edge toast band (`ground = fill`), eliminating rapid-toast shrink repaints and black side borders. (3) `lcd.cpp`: `CASET`/`RASET` coordinate caching in `set_window()`. (4) `ui.cpp`: `Menu::PdTrigger` opaque entry (`1.89x -> 1.10x`). Verified on HW: `hw_smoke.py --no-flash` **15/15 PASS** (`build/smoke/2e328fad/report.md`), `mi-sink-key` `priv_keys=True`, `stack low 7248 B free / 10976 B`, `irq stack low 1464 B`, `blackbox` `frozen=False` (0 `[FAULT]`), and visual screenshots `runs/qa/2e328fad/{ripple,pdtrigger,connection}.png` (edge-to-edge `"Read: 5 got, 2 unsupported"` toast, crisp 20 Hz Ripple, clean `PdTrigger`).
- **PD offer/rebalance stability & zero-wait UI/PD hot pins** (2026-12-06, `k2/integ` `e3304c8b` + `4ef9ad52`, HW `1.4.0-2-4ef9ad52` on Baseus 140W `2717:0000`, backup `runs/k2-backup-20261206T010534Z`). (1) `pd_held.hpp` (`spr_same`): ignores volatile PDO 1 bit 25 (DRD) so pre/post-auth DRD flips preserve the held EPR list. (2) `HeldOffers::in_rebalance_grace` (2,500 ms) + `held::poll` / `held::showing_held`: preserves held offers & EPR across brief rebalances / Hard Resets (`pd reset` showed `stale: False` during the drop, then `stale: True` once grace elapsed). (3) `HeldOffers::capture_settled` (`epr_pending`, `kEprCoalesceMs = 600 ms`): stages an EPR-capable SPR list on initial attach until `epr_info_list` arrives or 600 ms elapses. (4) `link.ld`: pins `ListView::draw`, `draw_pill_box`, and `LinkAcc::feed_message` into the zero-wait hot block (`16,592 B` room). Verified: `hw_smoke.py --no-flash` **15/15 PASS** (`build/smoke/4ef9ad52/report.md`), `mi-sink-key` `priv_keys=True`, `stack low 7248 B free / 10976 B`, `0 [FAULT]`. Note: `4ef9ad52` also fixed `Makefile` checking `xiaomi_keys_priv.h` instead of `priv/.` so repeated `docker-build` runs in worktrees keep mounting `priv/`.
- **`v1.4.0` release verification (`k2/integ`, `f5a99abd`)** (2026-12-06, Baseus EnerFill FH22 140W `2717:0000`, backups `runs/k2-backup-20261205T235430Z` & `runs/k2-backup-20261206T000849Z`). (a) `make hard-gate`: **15/15 PASS** (text 743,396 B / 70,996 B free; `data` 4 B, `bss` 102,268 B, 12,892 B free RAM; PSP 10,976 B / 3,416 B static free; hot block 225,828 B / 18,856 B headroom; `sanitize-gcc` & `sanitize-clang` 0 reports; `K2_SPECROWS=1`, `K2_SELFTEST=1`, `K2_LAB=1` all pass). (b) `K2_SELFTEST=1` on-device selftest: **27/27 PASS**, 25/25 hot checks `zw=1` (`fc_proto` 2275 vs 2008 cyc, +1.1 us LTO inlining layout delta from `f5a99abd`, helpers remain in zero-wait flash `0x0802532c..0x0802549a`). (c) Shipping build QA: `hw_smoke.py --no-flash` **15/15 PASS** (`build/smoke/f5a99abd/report.md`), `mi-sink-key` `sink_key=7/10 priv_keys=True`, `memory` live stack low 6,824 B / irq 1,464 B free, UI QA (`runs/qa/f5a99abd/`: Home PD box, Link `63W PD3.1 [EPR] [PPS]`, Tools/`CHG LIB`, `CT SETUP`, `K2` notes, 180 deg rotation) clean, Light Charger Test (`ct_start.py --level light`: `4 pass, 0 fail, 4 skip, 26 not asked`, **Xiaomi: auth ✓**), 0 `[FAULT]`.
- **Worktree `priv/` key resolution & Xiaomi phone-side key selector (`mi-sink-key`)** (2026-12-06, `k2/integ`, HW `1.3.0-1174-46652864-dirty` on Baseus EnerFill FH22 140W `2717:0000` with backup `runs/k2-backup-20261205T224850Z`). `Makefile` resolves `PRIV_DIR` (`$(CURDIR)/priv` or `git rev-parse --git-common-dir` `priv/`), passes `-I$(PRIV_DIR)` natively, mounts `-v $(PRIV_DIR):/workspace/priv:ro` in `DOCKER_RUN`, and warns if missing; `xiaomi_keys.hpp` exports `kHasPrivKeys`. `pd::Sink` (`mi_key_`), `fusb302::set_mi_sink_key`, `Cmd::MiCableAuth` (`0x5C` sub-ops `2`/`3`), and `tools/k2_remote.py mi-sink-key` allow runtime selection of keys `0..9`. Verified on HW: `mi-sink-key` reports `sink_key=7/10 priv_keys=True`; sweeping all 10 keys `0..9` on the Baseus 140W showed every key produces distinct `0x27170205` / `0x27170108` HMACs and receives `0x27170208 = 1`, with post-auth `Source_Capabilities` unchanged (no >5 A / 120 W HyperCharge mode unlocked by key index).
- **Charger-test Results version and Charger header hero follow Link** (2026-12-04, `k2/link-epr3` 5ed052e7, cbaec1eb; HW 1.3.0-888-cbaec1eb, Baseus 140W alone on the top port; runs/link-epr3/hw). (a) The Results headline reads PD3.1 once the EPR list was heard, the Link's rule (`pd_version::epr_list_seen`, one helper; `Evidence::epr_list`, not journaled): Light run k5_light_results "PD3.1  QC3 5V  UFCS 15W" (884: PD3.0). (b) The Charger page header takes the slice's hero rule (`charger_hero_mw`): live CABLE 3A both 63W (k1, k2), LAST both 140W (k3, k4; 884 header 105W). Open: the card, `ct_start.py`/`k2_remote` summaries and the web still derive PD3.0 for such a run (the card has no EPR-list bit; Evidence flags are full).
- **Compat picker: rows read once, not per repaint** (2026-12-03, `k2/compat-picker` 6e542efc; HW 1.3.0-854-a5cacac5, K2 on PC USB, Baseus 140W awake on the top port (5 V, as on 847) and dark; 24 saved cards; screenshots runs/compat-picker/hw/h1..h6, v0..v4). pick_row_fn decoded a card from littlefs per row, and the RowList calls it ~10 times per repaint: on 847 the loop stalled (100 ms presses logged long, ping timed out, rows "Card N1"). The picker now caches the 8 visible rows in update() and re-lists ids only on a scroll or OK. Host: 0 reads per idle repaint and per in-window key, at most 1 per scrolling key (`test_picker_reads_bounded`). HW: every 100 ms press moved one row (16 and 10 in a row), ping 230-320 ms after each, names and watts shown (no "Card N" fallbacks), OK picked the focused card (N12; N22 with a sink into Result); sink and cable pickers fine; stack low 6720 B.
- **One PD-version label on the Link slice and the Charger header** (2026-12-03, `k2/compat-picker` a5cacac5; HW 1.3.0-854, Baseus 140W on the top port after `pd attach`, EPR list read: slice and Charger Info header both PD3.1, runs/compat-picker/hw/b0_link.png, b4_link_slice.png). The header's chip goes through the slice's `charger_pd_label` over the same merged offers: PD3.1 once the EPR list was seen (an offer at position 8 or later), not the wire name PD3.x. Host test red on the old header. Side issue: with no SCEDB the header hero (SPR best) and the slice hero (EPR list merged) can differ (host scene 27W vs 94W).
- **Link: CABLE 3A pill and Read as EPR cable** (2026-12-03, `k2/link-epr` 41c9d99d..6ff96bed; HW 1.3.0-811-cf4c93d5 (n*) and 1.3.0-813-6ff96bed (t*), Baseus 140W alone on the top port, K2 on PC USB; logs and screenshots runs/link-epr/hw/s3, t1..t4). The Charger slice wears an amber CABLE 3A pill when the K2 owns the contract, PDO1 has the EPR bit (or the SCEDB PDP is 10 W above the best offer) and nothing is offered above 3 A; the hero is then the best SPR offer (63W, not the 140W rating; the EPR list, 28V 5A and AVS 15-28V, is listed on the bare plug too and merged into the rows). Charger Actions gets "Read as EPR cable" first: one OK arms the built-in EPR 50V 5A (remembered like a Spoof pick), raises the Ra, holds the Rd off 1.5 s, re-attaches (one Get_Source_Cap under the Ra), drops the Ra once Ready, the re-read is over and SOP' has been quiet 1 s, then the Refresh survey reads caps, wire fields and the EPR list. A Refresh with a spoof armed and the overview's auto-wake with a spoof armed take the same path. Seen on HW: pill + 63W after a plain wake (t2_rewake_pill), the Actions row (t3_a), the read by keys and by `k2_remote action epr-read`: `[LINK] present: cable asked`, 20V 5A / PPS 5A / EPR 28V 5A / AVS 15-28V 5A, `done, asked 1, limited 0` (t3_d, n6); the auto-wake with the spoof armed from boot presents it (t1); the wake over a LAST held list (t2). Not seen: the outcome toast on screen (missed by the screenshot timing), the web #link / #charger pill and button (host node tests only), the self-powered comeback path (host test only), "Charger kept 3A" and "Cable busy. Retry" (host tests only). Inline: the row is blocked, nothing is sent (host test). Stale/empty causes fixed on the same branch, each red-first: the overview never re-woke a charger whose list was held (LAST: the held offers counted as port sense; f7354cba, 7ccbb206; HW t2); a spoof armed at boot blocked the wake (empty "Charger waiting", HW n0 on 811): the wake now presents it (t1); a source Soft_Reset during the auto read after Reset & re-read stopped the read and the abort released the attach (dark, `pdos` empty, 2/2 on 811/813): the read now rides out the renegotiation and a stopped wire run keeps the linger (3efdf9fc; HW 817 v2: Soft_Reset, read done, attach kept); a replug with the overview open was taken by the direct-plug line trial (Rd ~4 s, no VBUS) and the edge swallowed (HW 817, runs/link-epr/hw/s5 at up=632 s): a trial that lets go on a dark port re-arms the wake (HW 1.3.0-819: replug with the overview open, no key: trial, then `[UI] dark port: waking it` ~6 s later, 3 A list, CABLE 3A, 63W; runs/link-epr/hw/s6, x1). The spoof gate: an armed spoof blocks the auto read only while the charger sent an SOP' message within 1 s (cb75643f); the Ra blocks; cable presence and the Hard Reset recovery stay blocked by any armed spoof.
- **Tools reorganization: Battery moved into Tools, PD/Other sections, trigger renames** (2026-12-02, `k2/integ` `86999b56`, HW verified on `v1.3.0-786-86999b56`, `runs/hw-val-20261202-tools/{tools,tools_top}.png`). (1) **9-stop page ring**: `Pos::Battery` removed from `k2::ring` (`kCount = 9`: Home, Lines, Numbers, Graph, Ripple, Link, Tools, Log, K2); `Menu::Battery` wire ID preserved (`k2_remote page battery` works) and owned by `Pos::Tools`; `long_back` choices updated to `0..8` in firmware, `tools/k2_remote.py`, `tools/web/k2proto.js`, and `tools/web/k2.html`. (2) **Tools grouping**: `ToolsPage` renders two `RowList` sections with non-selectable dim headers (`PD` at top, `Other` below with a 2 px `kRule` divider): **PD** (`PD Trigger`, `PD Limit`, `PD Spec`, `PD Stress` when built) and **Other** (`FC Trigger`, `Battery`, `Resistance`, `Spoof`, `Charger results`, `Black Box`, `Sink library`, `Loop probe` when built). (3) **Trigger renames**: `PD Request` -> `PD Trigger` (rail `PD TRIG`), `Fast charge` -> `FC Trigger` (rail `FC TRIG`). Flashed with backup (`runs/k2-backup-20261202T113330Z`), verified `ping`, `memory`, and on-device Tools screenshots (`PD` / `Other` headers, divider, `Battery` in `Other`, `PD Trigger` / `FC Trigger` labels).

- **PD Spec tool, FUSB302 extras, R3.3 caps rules** (2026-11-29, 1.3.0-381-143c5f13 then 1.3.0-401-d09e9b66, desk charger reporting 2717:0000 PDP 100 W, caps 5/9/15/20 V 3 A and PPS 5-11 V and 5-21 V 3 A, a cable with no e-marker, runs/pdspec-hw). FUSB302: I2C fast timing in use, 100/100 Get_Source_Cap re-reads with 0 NAKs and 0 stretch timeouts (1 collision, 1 retry_fail), identity re-read ok, no VCONN fault. Tools > PD Spec: 6 families in 251 s, 28 pass / 2 fail / 10 skip, revision 3.2 heard. Real findings: pps_ps_rdy (87/652 over 27 ms) and 9V Prog barred (R3.2 Table 3.4). pdp_epr passes with the 3 A cable ceiling (it failed "20V fixed want 5A" before d09e9b66). Results, Detail, the card's PD SPEC section, and BACK disarming the armed START all checked on the device. Stack low 8240 B free, irq 1508 B. On 1.3.0-410-4476e756 (k2/pdspec-sce), a cold-charger START asks for SCE itself: "PDP 100W, ext", 28/2/10, i2c nacks 0. Empty fields read n/a (Detail rail checked on 1.3.0-406).
- **Running ladder2, draw protocol, spec settle / slow-fall guard** (2026-11-28, 1.3.0-329-152cfc36, UGREEN ISMARTWARE 65 W 2FE6:0000 straight on the K2, no load, runs/2026-11-28-ugreen-qa). Deep run 42 pass / 0 fail / 18 skip, card 3 (60 steps). Running: end labels 2 decimals at the axis ends (10.08/7.92, 21.80/4.20), no overlap, no empty ladder, no stale glyph fragments over 50 screenshots; "Spec n/N" per family; framed passed PD cell dim. Spec stage end done, no Overvoltage after the PPS 11 -> 3.3 V fall (24 pass, 1 fail: PPS PS_RDY 31.0 / 35.9 ms vs 27 ms). memory: stack low 7416 B free, irq 1432 B. User watched a second Deep run: no red flash on the 20 -> 5 V spec moves. Home under a power bank load (15.07 V, 0.33 A, inline): hero 4.986 / 4.911 W tracks state 5.00 / 4.93 W, Max/Peak line live (runs/2026-11-28-home-load); OnePlus 15 charging inline over PPS 3.3-11 V 4 A, the phone ramping 7.06 -> 7.35 V at ~25 W: hero (V and W modes, two rotations) tracks the readings, Max/Peak and the PD request cell (7.78 -> 7.98 V 3.5 A) live, no frozen value (runs/2026-11-28-home-op15). Seen: the progress total went N/53 -> N/52 at the spec stage.

- **`k2/bugfix-sweep` on Anker IQ3 (`1.3.0-211-417890e5`)** (2026-11-26, `417890e5`, K2 on Anker IQ3 60 W `5/9/15/20 V 3 A` + `PPS 3.3-16 V 3 A` with `inline: false`, `runs/hw-bugfix-sweep`). Verified: flash with backup (`runs/k2-backup-20261126T182913Z`); `hw_smoke.py --no-flash` **15/15 PASS** (65 log lines 0 `[FAULT]`, INA226 / VDD `3307 mV` / MCU `51.2 C`, 7 page screenshots, presses, fake PDOs); `SharePage` on Card #4 (`card4-qr-link.png` shows `"Scan: full results"` with no `1/2`, while `card4-qr-k2.png` shows `"XIAOMI 100W 1/2"`); `QrTestPage` (`qrtest 18 2`, `qrtest.png` `25,470 B`); `pd-limit` `(d)` Cut choice `keep 20V 0.25A` persists across `pd-limit off` and UI re-entry (`limit-confirm-keep.png`, `limit-confirm-persisted.png`, `CONFIRM` unclipped); `charger-sweep-depth phone` + `charger-level deep` on Anker IQ3 completed `49/49` steps (`Card #23 ANKER 60W`, `fp=1295E188`, `291A:0000`, `runs=2`, `PPS 3.3-16V 3A` whole range `err +61/+79/+127 mV`, peak `16.2 V` at `16.0 V`, `cards steps 23` plain + JSON); `memory` `stack low 10064 B free` of `14016 B` (`13608 B` now, `irq stack low 1152 B`, `static RAM 80.9/96.0 KB`, `firmware 745.8/750.0 KB`, `slowest save 116 ms`). Not exercised in this run: `Sink sheet Ready, EPR` (no EPR charger / inline sink), live `"No PD offers seen"` (Anker IQ3 offers PD), `pd-limit` `(a)` landscape rotation & `(c)` `[LIM]` log line, and discharged 2S phone `13.0->13.1 V` capture.
- **Report cards VID/PID capture & screenshot readback** (fixed `2e6e67da`, `e844e8de`, `84538956`; verified 2026-11-26 on `1.3.0-199-ad1386e6`, `runs/hw-deep-140w` and `hw_smoke.py`). Charger VID/PID is stored on cards (`2717:0000` on Card #4) and Cards list/Detail/Group screenshots render cleanly without starving the scratch arena.
- **Deep Charger Tests (140 W EPR & 67 W) + Cards UI/QR inspection on `k2/pd-audit-card-steps`** (2026-11-26, `1.3.0-199-ad1386e6` / `v1.3.0-199-gad1386e6`, `runs/hw-deep-140w`). Verified read-only on boot `37`: Card #4 (`XIAOMI 100W`, `fp=F9B73CB9`, `2717:0000`, `pdp_w=100`, `runs=10`, `level=deep`, 9 PDOs, `epr=['28V']` at `27.9 V 5 A` = 140 W EPR, `PPS 5-11V 5A`, `PPS 5-21V 5A`, `EPR AVS 15-28V 5A`, `UFCS 11 V`, `QC2 12 V`, `QC3 11.8 V`) stored **63/63** steps; Card #29 (`67W`, `fp=4C9EE52E`, `level=deep`, 6 PDOs, `PPS 3.3-11V 5A`, `QC2 12.1 V`, `QC3 11.8 V`) stored **50/50** steps; Card #11 (`level=light`) stored **36/36** steps; `k2_remote.py cards steps` (both plain text `_render()` and `--json`) decoded all steps cleanly; Cards `Mode::Detail` (`cards-detail.png`, `cards-detail-scroll.png`) and `Mode::Group` (`cards-group.png`) rendered with 0 truncation and `2717:0000` VID:PID; Long-OK QR Share (`cards-qr.png`) `#2c.` URL (`649` chars, `449 B` v2 record) decoded via `tools/k2_qr.py decode-link` with `_store_crc_ok: true` and full Deep spec + 3 sweep graphs (`steps_blk` omitted by design over `kMaxCardDeepV2 = 659 B`); `memory` `stack low 10544 B free` of `14016 B` (`13608 B` now, `irq stack low 1188 B`, `static RAM 80.8/96.0 KB`, `firmware 744.9/750.0 KB`). Not exercised in this read-only check: live `identity` (`VBUS 0 mV` idle without `pd attach`; Card #4 saved `2717:0000`) and A-to-C BC1.2 DCP (`dcp_check_allowed`).
- **Report cards v14 per-step storage, Cards ResultGrid, single-QR `#2c.` with steps, and `hw_smoke.py` on `k2/pd-audit-card-steps`** (2026-11-26, `1.3.0-199-ad1386e6`, K2 on 60 W PD3.x 6-PDO charger with no inline load). Verified: `hw_smoke.py` **16/16 PASS** (flash with backup, ping `up 3228 ms`, `git hash matches HEAD` `v1.3.0-199-gad1386e6` vs `ad1386e6`, 20 s log 66 lines no `[FAULT]`, INA226 / VDD `3305 mV` / MCU `50.2 C`, 7 page screenshots, remote presses, fake PDOs); `charger-level light` + `charger-test start` completed `39/39` steps and updated Card #28 (`fp=0152F8AB`, 60 W, `runs=2`, `level=light`); `k2_remote.py cards steps 28` (both plain text and `--json`) returned all 39 per-step results (`[0..38]`); Cards `Mode::Detail` ResultGrid (`USB PD` 5/9/12/15/20 V 3 A, `PPS 3.3-11V` 3 A, `Xiaomi` struck `auth`) and `Mode::Group` sheet rendered with no `"Per-step results are not stored"` footer; Long-OK single-QR share URL (`#2c....`) decoded by `tools/k2_qr.py decode-link` with `_store_crc_ok: true` and `steps_count: 39`; `memory` `stack low 10168 B free` of `14016 B` (`13608 B` now, `static RAM 80.8/96.0 KB`, `firmware 744.9/750.0 KB`, `slowest save 82 ms`). Not verified on this charger: `identity` (this charger sends no Discover Identity ACK).
- **Twin Prove live keeps the Ra mode** (k2/twin-ra, merged f64c2520; verified 2026-11-26 on 1.3.0-157-f64c2520, K2 straight on an Anker 100 W charger, runs/carry). Before: Prove live's Hard Reset re-attached without Ra, the charger fell back to 3 A and the twin proved 60 W (`limit: cable 3A`, prove-3.png). After: `emarker spoof generic` + `pd-reread --ra on --line 2` (20 V 5 A, PPS 5 A), `twin run 1 --confirm` -> 65 W ok 20 V, spoof requests 1 -> 3, offers still 5 A afterwards, page `proved 65W`, `limit: device max` (prove-ra-fixed.png). Not checked: Prove live without Ra; Ra dropped on a real unplug; the wake path still drops Ra via rd_for_run(false).
- **Layout upgrade with carry: 750 KB app, pooled packed storage, twin on** (k2/storage2 + k2/carry, merged e538b09a, e10a4d45; verified 2026-11-26 on 1.3.0-153-e10a4d45, flashed over 1.3.0-128 with `k2_flasher.py flash --auto-dfu --restore`, runs/carry). The flasher extracted the old 111-block volume (18 files) from its backup; `fs restore` wrote 7 of 7 restorable files ok (prefs, usb, cable cfg, cable Veetone 240W, battery runs 4/5/6), skipped only the /jr journal. After boot: `cards list` 27 cards (was 27, moved from the old ring into 8 /rc files), `emarker list` keeps the cable, `battery` lists runs 6/5/4, `fs check` ok (16 of 105 blocks), `memory` card/BB storage on, image 733.5 of 750 KB (16.5 KB free), Tools shows Twins, Spoof dim. Not yet checked on the K2: twin learn/Save as twin, BB capture in the debug ring, `fs scrub`, battery `live.rec` resume.
- **UI audit fixes + decisions** (k2/uikit + k2/uikit-fix, merged 2375b46e..30febc99; k2-qa walk 2026-11-26 on 1.3.0-128-30febc99, runs/uikit-hw/qa). Verified: Settings identity header (version font 24, uptime ticks), toggles On green / Off dim, dim tails; Home dim words (no `--`), green flow arrow; Tools `Charger results`, sentence-case notes; navy + cyan rail title on Link, Settings, Tools, Cards, Black Box; Charger results and Black Box lists render; stack low 15144 B. Not verified (no PD contract seen after the flash, `pd-rescan` did not bring caps back): Link chip row as dim text, E-MARKER volts first (no e-marker cable).
- **PD Limit one-screen overview + Cut choice** (k2/limitui, merged b304a2ec; verified 2026-11-26 on 1.3.0-93-b304a2ec, 100 W charger 5/9/12/15 V 3 A, 20 V 5 A, PPS 3.3-11 V 5 A -> K2 inline -> laptop; runs/limitui-hw/qa). Overview badges match the charger, Apply `5 PDO+PPS 100W`; Fixed to 15 V dims 20 V, PPS struck `cut by Fixed`, tail `4 PDO 45W`; Confirm opens on Cut `drop PPS` / `4 PDO, 45W peak`, OK -> `keep 20V 0.25A` / `5 PDO+PPS, 55W peak`. Armed keep: status `cut keep 0.25A`, forged pos 5 0x00064019 (20 V 0.25 A), pos 6 PPS unchanged, laptop requested pos 4 (15 V 45 W), 0 rejects, VBUS 15.13 V. Armed drop: `forged list 1: 4 objects`, VBUS 15.13 V. Off: back to 19.7 V. Back mid-edit restores the row. Back-to-back CONFIRM presses work (the 5 s window is by design). Stack low 15128 B, no reboot.
- **Rings come up again** (k2/ringfix, merged 8502d936; verified 2026-11-26 on 1.3.0-81-8502d936, K2 inline charger -> K2 -> laptop). Before: `memory` said `card/BB storage: off, run not free at 0x080E5000`, Cards and Black Box showed "Storage off" (runs/ringfix-hw/off-*.png). `fs reclaim` dry run: 19 sectors; `--confirm` erased them; after a reboot `files ... of 111 blocks`, `card/BB storage: on`, 27 old cards listed. A light CT updated card #8 (runs=3); Black Box captures reloaded after a reboot. Cause of the dead end (2026-11-22 backups): stock 5.8 erased 0x080C6800 + 0x080E4000/4800, then a factory wipe on an ungrown boot erased only the 90 base sectors; fixed by the content-based wipe.
- PD Limit wizard fixes (`k2/limitfix`, 2026-11-26, K2 1.3.0-65-7e85c7d7, charger -> K2 inline -> laptop, no caps seen; runs/limit-verify):
  Tools PD Limit row tail `Off` / amber `9V` when armed (chevron gone); step 1 rows read `no caps` with no caps known (Review & Apply keeps
  its chevron); amps stepper floor 0.25 A (`kLimAmpFloorMa` 1000 -> 250, `~5W ceiling` at 20 V); `pd-limit set --fixed 9V/0.25A` arms,
  `pd-limit status` reads armed, `pd-limit off` clears. With real caps (after the charger re-sent them): step 1 `Max`/`Max`/`none` +
  `100W`; all-Max Apply says `Set a limit first`; Fixed 15V -> Apply shows `CONFIRM / resets active link`, the second press resets the link,
  the laptop requests forged pos 4 (15 V 3 A) and VBUS reads 15.13 V; `pd-limit off` returns it to 19.75 V. Also seen on 1.3.0-56 (runs/qa-pd-limit-2026-11-26): Tools names/order, step dots,
  Fixed/PPS/AVS volts and amps steppers with chips, Review summary, Back one level.
- Twin size pass (`k2/twin-fit`, merged 7e85c7d7, 2026-11-26; host tests): `K2_TWIN=1` 741,840 -> 738,744 B (-3.1 KB, library/wire/usbdata/
  present/shell compaction), still ~19.9 KB over the 718,848 B region; default `K2_TWIN=0` unchanged (+8 B). Twin ~29 KB by part: page 9.8 KB,
  twin_hw + poll_twin 5.2 KB, logic 4.0 KB, library 3.5 KB, remote 2.6 KB, shell 1.8 KB, pulled-in shared 1.5 KB (runs/twin-fit in that
  worktree). A page rewrite saving 3.7 KB changed copy/layout and dropped `Ask charger again`: reverted, needs a user-approved layout.
  Not a hardware item; listed here with the twin flash budget for the next decision (grow code into littlefs, or cut twin).

- Code compaction Waves 1 & 2 (`k2/code-compact`, merged `cc879dbf`, 2026-11-25): VOOC wake burst dedup (`fc::fill_vooc_burst`), `K2_PSV` + `strpack::assign_sv` (`char_traits` `-1,872 B`), out-of-line `mix_u32`/`pg::mix_*` in `K2_HOT_BLOCK` + `mix_pod` (`ConnectionPage::update` `-440 B`), `_sub_I_65535_0.0` trim (`-104 B`), `StrBufBase`/`FieldBase` de-templating, `remote_proto.hpp` `kCmdGroupTable` + shared helpers, `diag::line` `consteval` 8-bit bytecode table (`-2,220 B`), `Runner::poll_impl` split (`12,052 -> 3,716 B`) + table-driven `plan_unit`. Shipping image `706,864 B` (`11,984 B` free below `0x080B3000`, `-4,092 B` vs `0a06cf5f`); verified on K2 (`v1.2.0-444-37fe266f`): `make perf-check` 24/24 passed with zero regressions, `tools/hw_smoke.py` 15/15 functional checks passed.
- Selftest performance matches or beats the 1.0.2 baseline (**was "Selftest slower than the 1.0.2 perf baseline"**, 2026-11-25): fixed on `k2/sweepsum` (`5b66e0f1`, `cd60c779`, keeping `sweep.cpp` off `-Oz` and pinning `strpack` + vendor/SVID names in `K2_HOT_BLOCK`). Verified on K2 (`1.2.0-438-97820ce5` `runs/perf/check-2026-11-25c.txt`, and re-verified on `1.2.0-444-37fe266f` after `k2/code-compact`): all 24/24 checks within tolerance or faster (`scale_div -2.6%`, `sweep_sum -2.1%`, `rd_slow -19.2%`, `text_aa -2.0%`).
- PD limiter on a strict charger (**was "PD limiter: a strict charger refuses the re-offered Request, status still 'limited'"**, 2026-11-25): fixed on `k2/limstrict` (`f19e335b`, `1593dc01` — Limited only after Accept + PS_RDY, forged list reuses sink's newest MessageID, unseeded arm resets link first). Verified on K2 (`1.2.0-428-d29d9c9d`, `runs/limiter-2026-11-25/canon`): 12 V and 5 V limits accepted cleanly and off restores 15 V (refusal/give-up fallback path remains host-tested only).

- Screen no longer turns off while navigating (2026-11-23, user, K2 1.2.0-100, Cable tab): `idle_hw::service` ticked with
  the loop's `now`, older than a press stamped in a wait loop; `idle::Machine::advance` read it as a 49-day idle
  (`idle_s` 4294967) and went Off. Fix ac081b55: an older stamp adds no time (`test_idle`).

- Reboot bridging works again (**was "Reboot bridging dead since the SRAM canary"**) (2026-11-11, IQ4 self-powered charger test, card 65): after a VBUS cut
  the K2 came back plain with no Rd, the charger saw no sink and the K2 stayed dark (found with Rp on CC2, VBUS 0).
  Cause: the `.noinit` SRAM canary of 71bd2345 (ROADMAP "Stale Rd marker") never survives a dark on this board. The
  retention probe of 29ba54a0 (`bootinfo` `sr=`) read 0 of 32 words after a 1 s PC-cable dark; the backup registers
  kept the session record (`bp=`). So every comeback judged `/rd.rec` stale. The HID-cable loop hid this, because it
  powers the K2 through the dark.
  - Fix (7c035f66): the voucher is `session::backup_alive()`, the checksummed session record in DR22..DR37 that every
    boot writes. A short dark keeps it; a real power loss zeroes it. The SRAM canary is gone; `ri=` in `bootinfo` shows
    the decision (kind, pin, voucher, host) for every cold boot.
  - Validate: a self-powered IQ4 charger test (PLUS boot, no HID loop, no PC) that cuts VBUS comes back by itself and
    finishes; afterwards `bootinfo` on a comeback boot reads `ri=s2yn` (or `a2yn`). Still to measure: how long the
    backup registers last in a dark (1 s kept, a minutes-long unplug lost them). A charger whose dark exceeds that limit
    still breaks the bridge.
  - Verified: the user's IQ4 self-powered full charger test came back after every VBUS cut and finished (`resumed 2`,
    `bootinfo` after it `ri=s2yn sr=0 bp=11:1`, 2026-11-11).
- The K2 attaches in time for the source's offers (late-attach bug, 2026-11-11; NOVOO -> K2 -> Legion side port, which
  failed 3 of 3 before). Cause: an attach latched on a line reading low while the other net sat in the Rd window, the
  unattached scan at only 2 Hz, and the scan not running at all during a long redraw (a ~150 ms Home repaint as VBUS
  appears). Fix: `pd::ScanPace` (`pd_scanpace.hpp`, kicked by a no-Rp detach, a VBUS rise or a new Rd-window line),
  `pd::rd_window_override` for the low attached line (6cbb12bf), and `fusb302::scan_service()` from the LCD idle hook
  (77a384e8). Evidence: 6cbb12bf 8 of 9 (the miss was the repaint stall), 77a384e8 10 of 10 on CC1, every attach decoding
  Source_Capabilities first, no reboots (`runs/2026-11-11-late-attach/`, verdicts by `tools/cycles.py` there).
- PD trigger fixed (request a PDO, PPS voltage) and PPS on a lone charger; PPS stepping up and down in small increments.
- Identify on a Pixel (identity, SVIDs, modes, sink caps).
- The charger test: PD fixed, PPS, AVS and EPR steps, and the legacy units, with report cards (CHARGER_TEST_FLOW,
  CHARGER_QUIRKS).
- QC 2.0 / 3.0 (continuous and Class B), Huawei FCP / SCP, Samsung AFC and UFCS on real chargers (per-charger passes
  in CHARGER_QUIRKS; UFCS on a Baseus FH22, 2026-11-07).
- Spoof of a saved cable on the top plug: a Baseus 140 W offered 5 A and EPR 28 V with no e-marked cable
  (2026-11-06).
- USB network link and the dashboard at http://192.168.7.1/ (K2_NET=1 builds only).
- E-marker read and save (library, `CABLES/*.JSN`).
- Black Box capture and persistence across power-off.
- Inline-load loop fix (PD detect while a load is inline).
- Self-powered 6 A by a planned re-attach (2026-11-09, 1e3b67b): PLUS boot on a CUKTECH 120 W C1, the built-in
  CUKTECH 6A identity, START blinks the K2 off once and the run restarts by itself; card "PPS 5-11V 6A: whole range,
  PPS 5-20V 6A: reached 19.9 V". The same build ran a self-powered Apple PD 2.0 charger to the end.
- Charger-test grid follows the run (2026-11-09, 971cac4 on the Anker splitter): rows listed in execution order,
  fixed PD rows first and the Mi 6A row after them (screenshot `runs/anker-split/s2.png`, local).
- One Request in flight and the verified 5 V release (2026-11-09, 3a37f22, Anker splitter re-announcing mid-run):
  a single PDO 1 Request after the re-announce, VBUS back at 5 V, run "done" instead of "unsafe (5V release
  failed)" (Black Box `runs/anker-split/bb12.txt`, local).
- `pd attach` takes a fixed PDO at the target before a PPS / AVS range (2026-11-11, 27780f2a on 1.0.0-515, NOVOO RG100
  alone): a second `pd attach` 5000 had picked the PPS APDO (PDO 5) on 511; on 515 5 V -> PDO 1, 9 V -> PDO 2, 12 V ->
  PDO 5 PPS at 12 V (`runs/2026-11-11-novoo-alone/after-515.txt`, local; `pd::pick_attach_pdo`, `tests/test_attach_pick.cpp`).
- The lease settles on a held 5 V contract (2026-11-11, 13e6a618 on 1.0.0-515, NOVOO RG100 alone): after a twin run that
  ended on a held PDO 1 contract at 5.10 V the lease read "not armed ... ended: settled" instead of staying armed into a
  needless stop (`runs/2026-11-11-novoo-alone/after-515.txt`, local; `lease::safe_5v`, `tests/test_lease.cpp`).
- Abort after a twin run (2026-11-11, 1.0.0-511, NOVOO RG100 alone): `pd-reread --abort` after a twin run released the
  lab attach; the earlier "abort ignored" report did not reproduce once the attach-owner fix 4fd3c9ac was in.
- The driver's own PDO 1 answers no longer count as a user hold (2026-11-11, 04fe4644 on 1.0.0-518, NOVOO RG100
  alone): after a twin run `pd status` reads `held=True(auto)`; `pd attach` 9000 reads `held=True` with no `(auto)`;
  a charger-test START right after the auto hold ran PD + QC2 in 60 s (64 s with no hold before it) with no
  "release check not answering" fallback (`runs/2026-11-11-auto-hold/`, local; `Sink::answer_5v`, `pd::user_hold`,
  `pd::auto_own_hold`, `tests/test_charger_test.cpp` `test_an_auto_hold_counts_as_released`). Why `held` itself stays
  set: the sink answers a re-announce in Requesting / Transition only while held (tSenderResponse Hard Reset otherwise).

## Current bugs

- **Report tables clip between 700 and 1023 px** (2026-12-08, found on `k2/site-review`): the wide column sets (offers, caps rules, ranges, steps, transitions, passes) overflow their fixed columns below about 1024 px; 1280 / 1024 / 420 are clean.
- **Offers fingerprint row on EPR lists** (2026-12-08): `offersHtml` hashes every word of the list, but `card.fp` (report_card::fingerprint) is over the SPR Source_Caps only (Baseus: 6 words match F9B73CB9, 9 do not); a list read from a sidecar may show a fingerprint that is not the card's.

- **Standalone e-marker reads fail (`SOP' RETRYFAIL`) on several `Ra`-on-`CC2` cables despite original-firmware (6.0) GPIO/register parity** (2026-12-06, `k2/integ`). Cables with `Ra` on `CC2` (including a cable verified working on the original firmware (6.0) in the bottom port with HID connected, as well as INJOINIC 240W, Hagibis 240W, White Baseus 240W, and Canon USB 3.2) return `SOP' RETRYFAIL (no GoodCRC)` on standalone `action emarker` even after enabling `PB15 = HIGH` + `PC14`/`PC15 = Mode::Analog` (`VCONN_CC2 = 3.04 V`, `ra-probe cc1_st0=0x23 cc2_st0=0x01`) and testing `PB13 = HIGH` (biased `D+`/`D-`/`CC1`/`CC2` to ~1.71–1.99 V and broke idle sensing with no e-marker benefit) plus the original firmware's exact FUSB302 register sequence (`RESET=0x03`, `MEASURE=0x3C`, `CONTROL1=0x03`, `CONTROL3=0x06`, `CONTROL0=0x0D`, `POWER=0x07`). Unplugging the cable confirmed `ra-probe` returns `0x23/0x23` (so `Ra` on `CC2` is genuinely the cable, not an internal board load). 2026-12-07 night, `CONVPOWER` 240W alone in the bottom port (Ra on CC2 per the pull-down probe), experiment builds cycling scan variants (`runs/emk-alone/`): no GoodCRC with Rp on the TX line at 80/180/330 uA (the original firmware writes HOST_CUR 3A), Rd on the TX line, no PB15 boost, PB13 high, a 300 ms VCONN wait; VCONN measured during the scan: 3.04 V on CC2 (the Ra line, the one that matters here), >= 3.28 V on CC1 (ADC full scale). The same cable answers at once when the charger powers VCONN through the K2's passthrough. Working theory: the K2's VCONN reaches the port through the PC14/PC15 switch and arrives too low on CC2 for this e-marker; 2026-12-07 later: flipped (Ra off CC2) also `RETRYFAIL` on both sw0 variants (`runs/emk-boost/alone-flip-1207`); expected, since the 3.28 V on CC1 was unloaded and both lines sag to about the same level under an Ra. Found on the way: with Ra off CC2, `emarker probe` refuses (`a source level sits on a CC line`) because the K2's own ~1.62 V idle CC2 bias reads as an Rp, and the post-scan probe gives `verdict=none flags=2`, so the probe can only ever name CC2. Same evening, a short JOINSOON 240W cable (`060F`): the original firmware (6.0) read it alone only after wiggling it in the worn bottom port; back on `1.4.1-25-4a4f941a`, a loop of `action emarker` every ~4 s while the user wiggled read it on try 53 (`060F`, 5A 50V 240W EPR, USB 2.0, Ra on CC2, `sw0=0x24` attempt 0 GoodCRC after 2 ms; `runs/emk-boost/wiggle-1207`). So our standalone read path works; the misses are mostly the worn receptacle's contact, made worse by our ~3.0 V VCONN. Each read blocks the main loop ~1.05 s (keys wait). Retry built on `k2/emk-retry` (not verified on hardware): Link > Read cable that misses on a cable alone keeps asking from the PD service tick in short slices (no delay_ms; world replay: longest slice 3.9 ms, the answer's one-off cable session + repaint 80 ms) with "Reading. Wiggle cable" and BACK = Stop, until it reads, BACK, a page change, VBUS, inline or another chip owner; `[EMK] retry:` log lines; the screen stays awake while it runs (d494eca9). HW 2026-12-07 on 76b88944: JOINSOON and CONVPOWER both read alone while wiggled; two bugs fixed after: the ADC's CC levels under the retry's VCONN reached `cc_window_recheck()`, which took the chip and ended the retry after ~0.5 s ("Failed to read"); the Link page froze its facts during the retry, so a cable read before showed ID 0000:0000, 0A, 0V 0W rows under the toast. Known limit: a charger plugged in during a retry is not noticed until BACK (`poll()` is paused, the K2 shows no Rd, so no VBUS). To verify: JOINSOON 240W alone in the bottom port, Read cable, wiggle; keys stay live; then re-test CONVPOWER. The same `PB15` boost forced on an attached read (Baseus 140W + `CONVPOWER`, `pd attach 5000`, 2026-12-07) changed nothing: 3 of 3 variants `RETRYFAIL`, the CC cycle still reads it (`runs/emk-boost/`). Details in `docs/K2_PORTS_SPEC.md`; needs a logic analyzer / scope capture on `CC1`/`CC2` comparing the original firmware vs Open-K2.

- **UI QA walk 2026-12-05 findings** (qa-ui-1205, 1.3.0-1119-3bcd4ab0; branch k2/qa-ui-fixes, not verified on hardware). (1) Trends 1.985V after Ripple: not a bug, VBUS was collapsing (the next frame, 036, has a stale rail, then 5.00V live with the sawtooth gone: a charger dropout; first pass 029 read 5.024V). (2) Trends stale screen drew kStale (near white) beside the dim rail: fixed 71c1a5be, kDim like the rail. (3) K2 RX row "4 on CC-": fixed 79e63ae8, reads "4, CC off". (4) Trigger first frame at 180 deg: the charger was waking (stale rail before entry); the late bolt is the contract arriving (pinned 46b87af9), but the pick stayed on "PD offers" so OK read a dim Next: fixed d76439a7. Side issue: with VBUS stale, Numbers shows 0.00 while the rail and Trends keep the dim last reading.

- **Trigger: woken PD list drops mid-wizard** (hw-1205, 1.3.0-1119-3bcd4ab0, OPPO 63W top plug, `.claude/worktrees/integ/runs/hw-1205/trig-live.png`). First Tools > Trigger PD 9V after `pd release`: VBUS 41 mV, Rd off, list "no PD", no reset; a fresh attach worked (9.00 V). Failing log not captured; cause inferred from timing, not proven: `pd release` leaves Ready unheld, `contract_expired()` drops Rd after kSinkIdleLingerMs (30 s) since nothing on the Trigger page counts as engaged; a woken list (`Ui::wake_source` re-read, 5 V unheld) ages out the same way while the user walks Value/Confirm, then `update()` sees no offers and falls back to the list with no re-wake. "asked 0 mV" is not a fault: fixed PDOs pass mv 0 (the working run logs the same, RDO 0x2304B12C). FIXED, host-tested, **not verified on hardware** (cause confirmed on HW by the coordinator, Baseus, `runs/trig-repro/`: list open 28 s after `pd release`, then `[PD] Contract released: Rd off`): the open Trigger page (list or PD stage, not while an FC session owns the lines) touches `fusb302::sink_in_use()` each update, so the contract counts as engaged for `pd::kInUseMs` (1 s) after; once the page closes the linger runs as before. A list that lost its live offers but holds old ones reads "PD offers  asleep" / "Charger asleep: OK wakes it", and OK wakes it (`Ui::wake_source`, as on open); the cursor lands on the first offer. Tests: test_ui_pages `test_pd_trigger_stage_keeps_contract`, `test_pd_trigger_asleep_row_wakes`. HW check: `pd release`, open Trigger, sit on the list past 30 s: no `Contract released`; Send PD 9V works. Close the page: the line follows ~30 s later. With the charger dark and offers held, OK on the top row wakes it.
  **Verified on hardware 2026-12-05** (1.3.0-1129-d7288b0f, ZIMI/Xiaomi 50W top plug, `runs/trig-verify/`): cause first confirmed on 1125 (`runs/trig-repro/`: `[PD] Contract released: Rd off, unused for 30 s` 30 s after `pd release` with the list open). With the fix the list stayed up 45 s at 5.07 V, PD 9V reached Ready (8.98 V), Stop returned to 5.07 V, and the release line came 33 s after the page closed. The asleep-row wake is host-tested only.
- **Home pass length on device** (hw-1205, 1.3.0-1119): loop_max 83 ms, 251 passes over 20 ms, Home page_ms 82.6 (Link 12). Host shows no change across tonight's merges: `test_paint_survey` Home worst 8.9 ms / 6544 px and `test_ui_perf` Home worst 4447 px, identical at 6e887278 and 223cd0f4; Home paint code sits in zero-wait in both ELFs; `diag::evaluate` (every 250 ms on Home, `kRefreshMs`) is outside it. Next: QA `loop` reset, 30 s idle on Home, report elapsed_ms + loop_hist; 251 / elapsed gives the period (100 ms tick vs 250 ms diag vs captures).

- **Charger test: "5V release failed" leaves the charger up** (2026-12-04 overnight soak, 1.3.0-917-3fe62d09, Baseus 140W on the top plug; 2 of 228 runs, `runs/soak-1204-075137/run-01` (EPR spoof, after AVS 15V) and `runs/soak-1204-085015/run-02` (no spoof, after PD 9V)). After `[TEST] Return to 5V` no PD traffic follows for 10 s (no Request TX, no Accept/PS_RDY; every earlier return in the same run got both within ~300 ms), then `UNSAFE: unplug source 5V release failed`. VBUS stays at 15 V / 9 V, `busy=test-running` stays set and every later START / `pd-spec start` / `pd attach` is refused `busy` until `pd release` (prints `trigger aborting ... hard_resets=10`). No reboot, stack steady. FIXED dd2c3a53 + d5be9faf (host-tested, **not verified on hardware**). Cause (proven from the logs + host test): the release Request was never issued. In both runs the PD row ended ~400 ms into its 500 ms Hold with no verdict (back to Pending: `rows from 16` / `rows from 48` start at it) and UNSAFE came 10.0 s later (kRecoverMs, not 8 s): the row's lost-source retry (`retry_pd_row`) ran, which clears `pd_owned_`, and every runner release (`reissue_release`, the 250 ms re-ask, also in Unsafe) was gated on `pd_owned_`, so the sink was never asked. Run A proves the sink stayed held: its AVS keep-alive (EPR_Request `TX type 9` at +10.1 s, the Accept/PS_RDY at 16038583 answer it) and EPR keep-alives went on. The "Extended 0x10" is not the source's: it is the source's EPR_KeepAlive_Ack to the K2's own EPR_KeepAlive (`TX type 16`, extended, every kEprKeepAliveMs 400 ms); nothing owed. `hard_resets=10`/`12` is the boot count (pd-spec's Hard Reset family, +1 per cycle), unchanged across both failures: no reset was tried. Trigger (inferred): session and reset counts were unchanged, so `Lost` came from one VBUS reading under 1 V; both sat 5 / 36 ms after `[TCAP] frozen`, where `transcap` ends the INA226 fast mode (config write). Fix: the release follows the sink's own state (`sink_up`: user hold or Ready above 5 V, only with VBUS over 1 V: on a real loss the sink reads held until the driver's detach) whatever `pd_owned_` says, the retry waits for the sink's own release exchange (`sink_busy`), so the row's retry hands the contract back and runs again from 5 V; once asked, the sink's own path climbs retx, Hard Reset on an Accept/PS_RDY timeout, then the VBUS verify and its Hard Reset (not on a pinned-Rd / self-powered K2). A stop on an Unsafe run (every `ChargerTestSession::cancel` / `stop` caller: BACK, BACK hold, leaving the page, remote `stop` / lease expiry, `pd release`, `fc reset`, the trigger Hard Reset) asks the sink once more and ends it Stopped with reason Release (`[CT] unsafe ended by stop vbus=`), the fc release's rule: START works without `pd release`; the Unsafe alert goes with it while VBUS may still be up; a remote START on an Unsafe run is still refused `busy` until one of those. The lost path logs `[CT] pd row N lost: vbus= session= resets= sink=` to confirm the trigger. Tests: test_charger_test `test_pd_row_vbus_glitch_still_releases_the_held_contract`, `test_epr_row_vbus_glitch_...`, `test_stop_ends_an_unsafe_run`; test_ui_charger_test `test_back_ends_an_unsafe_run`. Ladder (coordinator decision A, 2026-12-04): the sink's own escalation is the ladder, no runner rungs; 0ef75e68 logs each step (`[PD] release: no GoodCRC, Request again (n)`, `[PD] release: VBUS N mV, 5 V asked again (n)`, `[PD] release: hard reset` / `gave up, no hard reset` on a pinned-Rd / self-powered K2). 5903a025 adds `k2_remote debug vbus-glitch` (DebugLink 0x25 op 2; busy when no test runs): the running test reads its next VBUS sample as 0 mV once (`[TEST] debug vbus glitch`). HW check: (1) on demand: Baseus on the top plug, START a PD-only run, during a row's Hold (`[TEST] Hold` in the log) run `k2_remote debug vbus-glitch`; expect `[TEST] debug vbus glitch`, `[CT] pd row N lost: vbus=0 ... held=1`, then the release Request with Accept/PS_RDY, VBUS at 5 V and the row asked again, the run ending Done (repeat with the EPR spoof on an EPR/AVS row). (2) Unsafe unwedge: not reproducible on demand; host test only. (3) soak as on 2026-12-04 (Baseus 140W top plug, EPR spoof and no spoof); pass = each `[CT] pd row N lost ... held=1` line is followed by the release Request, Accept/PS_RDY, VBUS at 5 V and the row asked again, never `5V release failed` with VBUS up. **HW 2026-12-04** (1.3.0-928-1ddaaab3, Baseus 140W, top plug, `runs/glitch-1204/{pd9,epr,avs}`): `debug vbus-glitch` during the hold of PD 9V (no spoof), EPR 28V and EPR AVS 21.5V (EPR spoof): each logged `pd row N lost: vbus=0 ... held=1`, `Return to 5V`, Accept + PS_RDY within ~0.6 s, the row asked again and passed ("passed on retry 1"), runs ended done with 0 fail. The natural trigger and the Unsafe unwedge are not yet seen on hardware (3 h soak `runs/soak-1204b/` running). **Soak 2026-12-04 afternoon** (1.3.0-928-1ddaaab3, Baseus, 3.08 h, 88 charger runs + 7 PD Spec, `runs/soak-1204b/`): 0 reboots, 0 bad lines, no `5V release failed`, stack low 6272 B. One natural trigger caught (`runs/soak-1204-155453/run-02`): PPS 5V row hold, `[TCAP] frozen` at t=11866.35 then 10 ms later `[CT] pd row 20 lost: vbus=313 session=195/195 resets=9/9 held=1 mv=5000` (true VBUS ~5 V, no session change, no reset); release + retry, row PASS. Confirms the trigger: one bogus low INA226 sample right after transcap freezes (leaves fast mode). **Post-transcap sample FIXED** 3a7eb886 (host-tested, **not verified on hardware**). Cause: proven that the value reaches the charger test through `power::poll()` -> `vbus_fast_mv()` (ui_hot.cpp) within one poll of `fast_end()`; one natural sample, an exact VBUS / 16 (313 mV = 5000 / 16 at 1.25 mV/LSB; the two overnight lines predate the vbus= log); inferred (chip-internal) that `fast_end()`'s config write (1 -> 16 averages) sometimes lands as a conversion ends and the INA226 divides that one sample by the new 16, keeping it until the next full 16-sample period (~4.5-5 ms); the rarity is that race times the ~1-in-4 chance a 20 ms poll lands in the window. Fix (src/drivers/power_monitor.cpp): `fast_end()` only asks; `power::poll()` writes the normal setup right after its own reads (still fast-mode, valid), so the next poll a loop period later reads a complete average; any read off that cadence within 6 ms of the write fails like a bus error (caller keeps its last value). A re-arm before that write skips the config write. A real loss is seen no later than before (same 20 ms poll + 4.5 ms conversion bound). Not covered: the arm side (16 -> 1) could in theory publish a high sample; no evidence, left alone. tests/test_power_monitor.cpp (real driver, fake INA226 with the switch artefact on every switch; fails on b74a2a08 with 313 mV). +120 B text, +4 B bss. HW check: a soak of ~300 charger runs (1 per ~100 before: a clean 88-run soak proves little) with no `[CT] pd row N lost` lines and `[TCAP] frozen` lines still coming (captures still recording); `k2_remote debug vbus-glitch` still forces the lost path.
  soak-1204c (1.3.0-934-c4c2c180, 2.77 h, 81 charger runs + 6 PD Spec): 670 `[TCAP] frozen`, 0 rows lost, 0 `5V release failed`, 0 `[FAULT]`. It stopped when the K2 dropped off USB at 19:47:20 mid PPS sweep (`runs/soak-1204-194536/run-01`): no fault line, no reboot (the K2 stayed powered from the charger); the user found a laptop-side USB contact loss and replugged. Not firmware.
  Soaks since, Baseus 140W top plug: soak-1204e (1.3.0-1008, 19 cycles) and soak-1205a (1.3.0-1119-3bcd4ab0, 10 cycles, 4.0 h): 0 `5V release failed`, 0 rows lost, 0 reboots, PSP low 6080 / 6776 B. The only fails are SCP 10 V / 4.5 V "acked, no change" (this charger, known). `[TCAP] frozen` logged 954 times in the soak-1205a run streams (`runs/soak-1205-*/run-*/stream/log.jsonl`; overnight.log does not carry device lines), 0 "pd row N lost". soak-1205b (1.3.0-1165-c83d9e65, 3 cycles, 1.06 h, after the UI/struct merges): same result; 0 lost, 0 release fails, 0 reboots, PSP low 6768 B, MSP low 1448 B, `[TCAP] frozen` 288, fails only SCP; PD Spec score 178/180, 9V attach 8.99 V.
- **Tools rail shows 4.98V with VBUS at 0** (2026-12-04, 891, Wake port Off, after a Light run): `state` vbus 1 mV, ADC dark, the opposite rail still read 4.98V (`runs/link-epr4/hw/1-tools.png`); the PD Trigger row's "no PD" was right. By design since 51dbfed6 (user pick 2026-12-04): the rail keeps the last steady reading, dim (`test_opp_rail_stale_is_dim`); QA 2026-12-05 confirmed the dim 5.00V. Closed.

- **TOPADRE 65W UFCS no longer answers** (HW 2026-11-30, 1.3.0-723-b0fc6f70; `runs/topadre-c1-723`; likely setup, not firmware). The 2026-11-07/08 passes (UFCS 5-20 V, five runs) were on the charger's own C1 cable into the K2's bottom port. Today: C1 cable, bottom port: handshake ok (`class=delayed fin=8070us`), no frame answered; flipped: "source lost" (worn bottom port). Charger's C2 port straight on the K2's top plug: no handshake at all (`rise=0,0 fall=0,0 fin=-1`), also on a fresh boot, after a mains cycle, PD-silent or under a PD contract, while QC2 5/9/12 V pass on the same lines. Control: Baseus 140W on the top plug, same build: UFCS 7/7 pass (`runs/baseus-ufcs-723`). Reading: UFCS is on the C1 cable only and the worn bottom port breaks the UART frames. To close: C1 cable on a good receptacle (a C-female-to-C-male adapter onto the top plug), expect UFCS 5-20 V. `proto_lab.py script ufcs` is stale (`fc` usage changed).
- **Fast-charge release stuck after a charger swap** (HW 2026-11-30, 1.3.0-723): after the TOPADRE runs the K2 stayed `busy: fc-release` ("5V release: wait (0 mV)") with both CC at 3.3 V and VBUS 0 on the next charger (Baseus), through a replug and `pd attach`; START refused ("tool busy"), Results showed "Unsafe VBUS: unplug source". Only a reboot cleared it. FIXED 409fe6dd + cb150800 + 6aafffd8 + 3ba29d8c (host-tested, not verified on hardware). Cause: `proto_lab.py script ufcs` sent `fc reset --json` (refused by the shell's parser), then its close sent a plain `fc reset` with VBUS at 0 (lab log 6406 s): `Ui::stop_fc` started `trig::Release`, which went Unsafe after 8 s and left it only at vSafe5. Busy, it refuses START and `pd attach`, so the passive K2 never put Rd on for the Baseus. Now the release ends after 2 s of VBUS < 800 mV (logged `[UI] fc release ended: no source`), an explicit `fc reset` rearms an Unsafe one, the shell takes `fc reset --json`, and proto_lab sends shell words without `--json`. HW check: (1) the original sequence: no charger, `proto_lab.py script ufcs` (no `err:` on `fc reset` in its log); `state` shows `fc_release` false within ~2 s, log has `fc release start vbus=0` then `ended: no source`; plug the Baseus, `pd attach` and START work with no reboot. (2) TOPADRE at 9 V held by a lab `qc2 9000 confirm` on the shell, unplug, `fc reset`: busy clears ~2 s after; plug the Baseus, START works. (3) `script qc2` with the charger kept plugged: `fc release safe vbus=50xx`, START works after it. **Verified on hardware** 2026-11-30 (1.3.0-734-32c29f1e, TOPADRE on the top plug, fresh boot, no Rd, VBUS 0): shell `fc reset` (no `err:`) started the release, `busy: none` 2 s later, then START ran QC2 5/9/12 V with no reboot (`runs/fc-release-hw`). **Follow-up 610d34f6** (host-tested, not verified on hardware): with no VBUS reading (power monitor offline, -1) the release ends after 15 s of no reading (`[UI] fc release ended: timeout`), where it stayed Unsafe for good; `fc reset` (remote or shell) on an Unsafe release ends it at once whatever VBUS reads (`ended: reset`), where it re-measured; on a Releasing one it keeps its deadline. The 2 s dark window stays (HW: VBUS < 0.8 V for ~0.9 s across a sink Hard Reset). HW check: (4) a PD charger held at 9 V by a PD request (an fc reset does not drop a PD contract, so VBUS stays off 5 V), `fc reset`: `fc release unsafe vbus=9xxx` after 8 s; `fc reset` again: `ended: reset` and `busy: none` at once, START works. (5) the 15 s timeout needs the power monitor offline (only when no INA answers at boot); no known way to force it: host test only. HW 2026-11-30 (1.3.0-739-84d675a8, TOPADRE): `fc reset` over a held PD 9 V contract went back to 5 V and ended safe (never Unsafe); a second `fc reset` at 5 V dropped VBUS to 0 and the release ended by the dark rule within 1 s, `pd attach` worked at once. The lab's reply to that second reset timed out. The Unsafe -> `fc reset` and the 15 s no-reading exits stay host-tested only (no way found to hold VBUS high against a release).
- **Reset & re-read drops the SCE PDP** (HW 2026-11-30, 1.3.0-689, ZIMI 50W power bank): after ACTION 8 GET_PDOS reads PDP 45 W "derived"; before it, and after a plain `action pd-rescan`, 50 W "sce". The Hard Reset path does not ask Get_Source_Cap_Extended again. FIXED c6936120 + 24cbbc7e (not verified on hardware): link_reset's on_refresh(Cycled) spent the attach's auto read while the Hard Reset kept the session and the next caps cleared the SCEDB; the sink Hard Reset branch now re-arms the auto read (`survey::on_link_reset`, `pd::AutoRead::rearm`), same gates, except that a user-held contract does not block it (as for a Refresh). Validate: `pd attach` (and again after `pd request 9000`), `action link-reset`, wait for `[SURVEY] done` in the log (a bank that stays dark is woken instead: wait for the `[REREAD]` result after "waking the source"), then `pdos` reads pdp_src "sce". **HW verified 2026-11-30** (1.3.0-699-661d548e, ZIMI 50W bank): after `action link-reset` GET_PDOS reads "derived 45" for ~2.5 s, then "sce 50"; the same under a held 9 V contract (`pd request 2`).
- **Rail read 8.98 V after a finished run** (same run; once, not reproduced): the screenshot of Results right after a medium run on the ZIMI bank showed 8.98 V on the rail; VBUS was 0 mV by the next read (bank asleep). Watch for it on the next QC-capable run.

- **OnePlus 15 inline, 2026-11-29** (1.3.0-608-b0778d43, Baseus 140W -> K2 top plug -> EPR cable -> OP15, dead battery; runs/regress-140/op15-inline, NOTES.md). The K2 transmitted nothing; the sniffer followed every PPS Request / Accept / PS_RDY (8.22 -> 8.70 V 5 A); a remote START was refused ("load attached"); no reboot, stack low 6336 B. Seen: the Baseus sent 5 Hard Resets when the phone asked for PPS 8.7 V 5 A at ~4.8 A (GoodCRC, no Accept), then held VBUS off with Rp up until a replug. Afterwards every attach offered 3 A: no SOP' cable query. Cause: the K2's **bottom receptacle CC contact is worn** (the 2026-11-25 note): the EPR cable's Ra reached the spare line only when wiggled (CC1 3.28 V -> 0.6 V for < 2 s); another cable gives 5 A (spare line 21 mV). Found and fixed in 21f92a36 (gate-quick, flashed 1.3.0-611, not verified on hardware): the loop guard tried a Hard Reset inline at a charger swap (refused by the inline guard), now acts only on a supply the K2 sinks itself; a device-armed spoof turned Auto-CRC on (SOP' enabled) for ~170 ms after each attach before the inline latch, now ACKs only beside an Rd of ours; the crossed-CC detector now hints for a loaded line beside a steady unloaded Rp. HW 2026-11-29 on 1.3.0-612: spoof fix verified (Xiaomi 6A spoof armed, charger attached inline: no Auto-CRC, the real cable answered VID 0x315C PID 0x0002, spoof 0 requests / 0 replies, caps 5 A; runs/regress-140/op15-inline/stream6-spoof); loop guard not re-triggered in 7 charger swaps (aux max 5.13 V, stream7-loop); crossed hint not reproducible (the charged phone now toggles, the worn pin hides the charger: "phone alone" is right). Open: the FUSB I2C counter jumped once (nackfail 0 -> 184) at the first attach.
- **Home: no amperage alarm on PPS** (user 2026-11-29, 655d3699; verified on hardware by the user 2026-11-30 with a PPS contract): A at or near the APDO limit is normal for PPS; W and fixed contracts keep their alarms.
- **VOOC / VIVO: vendor gate + quick give-up** (user 2026-11-29; the Baseus Deep run sat ~80 s in VOOC's PD-silent attach). The VOOC family and VIVO rows are skipped (`Reason::NotBbk`, "VID not OPPO/OnePlus/vivo") when the source's VID is known and is not OPPO 0x22D9 / OnePlus 0x2A70 / vivo 0x2D95 and no OPPO SVID was seen; with the VID unknown, START reads it first (Discover Identity + Source_Capabilities_Extended, 4 s bound). On a PD source those units give up after one 20 s window (no 60 s retry). HW checked on 1.3.0-600-52c813c5 (Baseus 140W, VID 0x2717, `pd attach` then Deep START): VOOC / VIVO skipped "VID not OPPO/OnePlus/vivo" with no attach, 38 pass / 0 fail / 16 skip (2026-11-28 baseline 38 / 0 / 19), no reboot, stack low 6384 B (runs/regress-140/baseus). On 52c813c5 a card holding the new reason failed its own check and was not saved (`kReasonCount` stopped at LinesOpen): fixed in 700603fd, HW checked (Baseus with a load on the other port, 40 W list: 31 / 0 / 16, card 10 "XIAOMI 40W" saved, runs/regress-140/baseus-shared2). Xiaomi 140W EPR (card 1, VID 0x2717): Deep 38 / 0 / 16 with the default Xiaomi 6A spoof (EPR skipped, cable limit) and 46 / 0 / 14 with `--cable builtin:1` (EPR 28 V 5A and AVS 15-28 V all pass), VOOC / VIVO skipped by VID (runs/regress-140/xiaomi-epr*). OnePlus 120W (VID 0x22D9 PID 0x0015, OPPO SVID): Deep 21 pass / 3 caution / 0 fail / 25 skip; the VOOC family ran (not gated) and each of VOOC / SVOOC / SVOOC65 gave up after one 20 s window (no 60 s retry), blocked by PD as known (since b0778d43 the first block skips the family's other units: HW 2026-11-29 1.3.0-608, OP C-to-C cable: VOOC family 23 s from attach to VIVO, was ~63 s; Deep 24 / 0 / 25, runs/regress-140/oneplus120-c2c, timeline in oneplus120-usba/stream). User 2026-11-29: a OnePlus phone runs VOOC on this brick over C-to-C, so "blocked by PD" there is the K2's side (the parked OPPO identity / AUTH issue), not the charger. USB-A to C on 1.3.0-608-b0778d43: no PD, VOOC detected (ident 0xA8), SVOOC ceiling claimed 120 W (<= 11 V, 10.9 A, protocol read, no load), OPPO auth unanswered, QC2 / QC3 pass, 14 / 0 / 25 (runs/regress-140/oneplus120-usba); card 13 joined card 9 under stable id A55B8134 (two cable lanes); PPS 5-21 V transitions 21->13, 13->9, 9->5 V carry overshoot cautions (runs/regress-140/oneplus120). Unknown-VID read HW checked 2026-11-29 (Anker IQ3 100W, 1.3.0-602-700603fd, warm START after `pd attach`): `[REREAD] started mask=0x03`, `[TEST] VID read: 0x291A (1083 ms)`, VOOC / VIVO skipped, Deep 24 / 0 / 22, card 12 "ANKER 100W" (runs/regress-140/anker-iq3). Open: realme has no VID on record; a non-BBK SVOOC product (SHARGE power bank) would be skipped if it reports its own VID.
- **Charger-test START right after `pd attach` does not start** (2026-11-29, OnePlus 120W, runs/wake-bug). Deterministic: `pd attach` holds a 5 V PDO 1 contract. (1) FIXED 6fa66e4d, HW checked on 1.3.0-595: START released it, `Sink::release` asked for PDO 1 again and the cable arm refused "PD request: wait"; a release at PDO 1 now only drops the hold. (2) FIXED (this commit, user's call 2026-11-29: the charger test may take over a released contract): the Ra mode refused "contract live" because a user's released contract was not the run's; `apply_cable` now marks a released 5 V PDO 1 contract as START's (`run_left_mark()`), a held one is still refused (test_ui_charger_test `test_start_after_a_finished_run_takes_its_contract_over`). HW checked on 1.3.0-598-6345bbb5 (OnePlus 120W): `pd attach` (held auto, 5 V PDO 1), then START: spoof on, source offers 3.25 A, Light run done (runs/wake-bug/takeover). ct_start.py crashed on a short status reply while the run set up; its poll now retries. ct_start.py also prints no reason for this refusal. A dark charger has no contract, so START without `pd attach` works.
- **Results grid may keep a stale partial row after an incremental paint** (2026-11-28, host, unconfirmed): on k2/pdo-order, while
  the stub answered Get_Revision with Busy (the spec stage started 3 s later; that stage is gone since `k2/pdspec-tool`, re-check the stale-row case on a Deep run without it), `test_ui_paint_census` scenario `ct.results` ended
  307 px off a whole render, in the grid's partly visible last row. With the stub answering Ok (timing as before) it is exact, so
  the fix was in the stub, not the page; the incremental path that missed the row is not found. Reproduce: make
  `request_revision()` in tests/ui_stubs.cpp return `pd::Err::Busy` and run the census.
- **LCD washed out grey on this K2** (2026-11-28, 1.3.0-329, user): the panel went grey / washed out; pressing a corner of the display changes it, it came back by itself. No display / backlight code changed in that batch: reads as hardware (panel flex or connector). Watch for it; screenshots cannot show it.
- **Home hero never finishes a repaint during a PPS ramp** (2026-11-28, host, present on 32fbb9d0): in `test_ui_flow_trend`
  Ramp (5 V to 20 V, 100 mV per 100 ms tick, one paint pass per tick) `ui.painting()` stayed true on all 150 frames and the
  hero kept its frame-2 reading (2.090 W for 56.7 W). Cause: not a restarting slice; the hero's delta paint went head, arrow,
  bar, sweep, digits and stopped at the first refusal, the Max/Peak head line (4180 px of the 4500 px pass) changed every tick
  and the digits were never reached. Fixed in `6ce8a684` (k2/hero-starve): digits first, Max/Peak and contract bar repaint only
  what changed, the deferred surface opens the next pass. Host: painting drains within 2 (rot 0) / 4 (rot 1) frames, hero lag
  <= 3 / 5 frames, panel exact after a hold (runs/hero-starve/png/flow_ramp_sheet.png). Not verified on hardware (with
  paint_more passes between ticks base already drained on 65 of 150 frames at one extra pass, so the device likely saw a
  lagging, not frozen, hero). Verify: a PPS ramp (`k2_remote` PPS steps) on Home, rotations 0 and 1, hero tracks the meter,
  heartbeat `stack_free` (paint_qty frame 976 -> 1000 B).
- **Home sweep strip may lose a lap after a long paint lag** (2026-11-28, host, unconfirmed): on 32fbb9d0, after the starved ramp
  above, holding the feed until `painting()` drained still left 905 px off a whole render (rot 0, x 128..223 y 48..61, the hero
  trend). Suspect `commit_qty_cell`'s strip catch-up: `steps = (cur - first + n) % n` drops whole laps when the unpainted
  lag reaches the sweep width. Not reproduced after the fix (held renders exact); a sweep part starved for >= 110 steps would.
- **UI QA leftovers 2026-11-26** (1.3.0-128, runs/uikit-hw/qa): Detail and Lines rail title cells are grey (ring view pages), not navy + cyan like the place pages: decide whether 2.18 covers them (2.18 is pinned for the user's visual review). The Numbers/Detail rail keeps `R --` in one telemetry slot. After a flash mid-contract the Link page says `Source never offered PD` at 19.7 V (Type-C) and `pd-rescan` did not recover the caps: wording fixed in `e96dc4b4` (`k2/fix-pd-sink-ui`, host-tested, not verified on hardware) to `No PD offers seen` (`include/k2/ui/text/connection.hpp`, `test_ui_connection_page` across 4 rotations); `pd-rescan` cap recovery stays open.
- **PD Limit: open items** (2026-11-26, after the k2/limitui verify on 1.3.0-93; runs/limitui-hw/qa). Fixed in `bcf3b23e` (`k2/fix-pd-limit`): (d) Cut choice persists in `UiContext::Remembered::lim_keep_cut` across off/on cycles (**verified on hardware** `1.3.0-211-417890e5`, `runs/hw-bugfix-sweep/limit-confirm-persisted.png`); host-tested, not yet verified on hardware: (a) landscape strike-through (`kit::draw_strike()`) and tallest Confirm + Cut layout (`test_kit`, `test_ui_pages`) and (c) `[LIM] t=%u armed: %s` logging `pd::lim_label()` when `limit_mw == 0` (`fusb302_cold.cpp`, `tools/logdb.json` id 803, `test_fusb302_scan`). Still open: (a) `k2_remote` rotation setter; (b) under a 15 V limit the laptop holds 15.13 V at 0 mA (charges at 20 V), no hint on screen; (e) Black Box grouping still unchecked.
- **Tools: OK opens a tool whose Open label is dimmed** (2026-11-26, 1.3.0-56; pre-existing, same in 114a3145). Spoof shows `load` and a
  dimmed Open, OK still opens `tools/spoof`. User 2026-11-26: Spoof stays dimmed as it is.

- **Sink sheet says "Ready, EPR" on an SPR contract** (2026-11-25, 1.2.0-438, 67 W charger with no EPR offers -> K2 inline -> laptop at PDO5 20 V 3.35 A; runs/reboot-2026-11-25/snk0.png). Fixed in `e96dc4b4` (`k2/fix-pd-sink-ui`, host-tested, not verified on hardware): `Contract::epr` tracks `EPR_Request` (`0x09`) vs SPR `Request` (`0x02`) in `pd_engine`, and `sink_rows()` gates `kRdoFEpr` on `(d.caps->valid ? d.caps->epr : ct.epr)` (`test_pd_contract`, `test_ui_connection_page`).

- **Unexplained software reset on 1.2.0-438** (2026-11-25, K2 on USB only, no source; runs/qa-2026-11-25c, runs/reboot-2026-11-25). During a k2-qa remote walk the K2 reset (reset flags 0x14000000, warm, cause SW) around a `press ok` on Saved cables (one cable) to open View; the host saw the USB drop at once and the device back 3 s later. Repeating Cable > Saved cables > OK > OK (View) with the log recorded did not reset. SW reset comes from the reboot chord, `reboot`/DFU over the remote, or the [FAULT] handler; the fault lines only go out live, nothing was recording, and no fault record survives the reset. Open: keep a recording running during QA walks; consider a .noinit fault record printed at the next boot.

- **A Done battery run was measuring again, unasked** (2026-11-25, run 6: ended by the end rule, read back done after;
  later it read resumed 2x, 2 gaps, manual end, +888 s with 13.144 Wh out, the inline laptop's draw; times inferred, local
  UTC+2). The counters fit one `reopen()` (Continue) plus one cold-boot resume (PIN POR at ~02:32:30; cause unlogged), or two
  reopens in one boot. `reopen()` is reachable only through Continue (Battery page, second OK within 5 s; `battery continue`,
  wire op 8; no op id collision found). The manual end: after Continue the cursor sits on End charge, so one OK pair ends it.
  Hazards found and fixed on k2/battbugs (host tests only, not verified on hardware): after End the cursor landed on Continue
  and a row that turned into Continue under a parked cursor (end rule, re-entry, stored view) took the next OK pair
  (25998a55); a clean running warm checkpoint of a run flash holds as Done resumed it and rewrote the record (fdfa74db). The
  v1 column fix (f0175176) does not touch version 2 records (test). Open: which press or op reopened it; `battery read 6
  --json` `gap_s` and the last curve points tell the readings apart (a same-boot reopen adds the whole stopped time to
  `gap_s`, a cold resume about a second), as would the device log's `[BATT]` lines from 01:45-02:32.
- **Home / state energy stayed 0 with negative current** (2026-11-25, charger on the top port, up to 57 W for ~40 min:
  `energy_mwh` 0, Home Wh/Ah 0, diagnose "Draws 0 W at 19.7 V, peak 0 mA"). Not a regression: EnergyMeter clamped negative
  power and current to 0 since the first release, and `pd::diag` took only positive windows. Fixed on k2/battbugs (c5887406,
  host tests only, not verified on hardware): both count magnitudes. Verify: charger on the top port, Home Wh/Ah and
  `state` energy_mwh grow, diagnose shows the draw and its peak.

- **PD limiter at 5 V: the sink re-requests every ~207 ms** (2026-11-25, runs/limiter-2026-11-25, not ours as far as the traces show). Only the 5 V limit loops: the forged PDO1 is the same object as in the 9/12/15 V runs that hold (5 V 3 A, unconstrained + DRD, as the charger's own), the sink's Request carries no capability mismatch, and no K2 frame sits between the repeats. Reading: the sink's own policy on a 15 W vSafe5V-only list. Open: compare the charger's raw PDO1 bits with ours (the trace prints only the decoded flags). The camera battery charger held a 5 V limit with no loop (2026-11-25, runs/limiter-2026-11-25/canon/5V), so the loop is the laptop's.
- ~~**Selftest slower than the 1.0.2 perf baseline**~~ moved to `## Verified on hardware` (fixed `5b66e0f1`, `cd60c779`; verified on `1.2.0-438-97820ce5` and `1.2.0-444-37fe266f`).

- **Volume budget understates the root pair** (2026-11-24, found on k2/battresume). `tests/test_volume_budget.cpp` fills each store alone, so the three `/bt<id>.rec` show 0 blocks; with the device's real root (settings, the six store directories, `/log.txt`) the root pair splits (+2 blocks) at the first compaction after the third run file, on the base firmware too (246 B records, write_file at phase boundaries). Addressed on k2/battresume: the runs moved to their own `/bt` pair (2 blocks, budget row updated) and `test_battery_runs_and_the_real_root` fills the real root. Open: a K2_PDSTRESS=1 build with every store at cap is now 2 blocks short (the largest `/jr` misses).

- **Battery recorder counts a moved-wiring discharge as "in"** (2026-11-24, 077dd1d9). Full bank on the K2 input, laptop on the output, `battery start discharge` with wiring moved: the monitor reads the bank-to-laptop flow as negative current (direction down, -862 mA at 20 V; the same sign as charger-to-bank earlier), so after 23 s the status read in 0.321 Wh, out 0.000 Wh. BATTERY_RECORDER.md says moved discharge = forward = out. Either the input/output port mapping or the sign rule is reversed. Also: the recorder stored a run with 0.000 Wh in and out; such runs should not be saved. Fixed by 05313146 (columns by kind) and c69d052e (empty runs); the version 1 records written before it now read their energy from the phase's own column (k2/batteff).
  Fixed on k2/battfix (05313146, c69d052e), host-tested, not verified on hardware. Root cause: the firmware's positive current is bottom port to top port (charger on the bottom); the recorder read it as charger-to-bank, so with the charger on the top port every column swapped. Each phase now takes its dominant direction as its own (charge = in, discharge = out). Empty runs (under 1 mWh both ways) are no longer saved, and the start no longer writes a file. A record from the old firmware: swap a phase's in/out (Wh and mAh) when its dominant column disagrees with its kind; the totals are exact.

- **PD limiter gives up when the sink requests a 0 mA object** (2026-11-24, 077dd1d9, 100 W charger -> K2 -> power bank). From a 30 W limit (9 V contract), `pd-limit set --fixed 15V/3A`: the bank requested position 4 (20 V, forged at 0 mA) with 0 mA (RDO 0x41000000) twice; the limiter counted "ignored" and turned off ("the sink ignores it"), leaving 20 V. The same 15 V limit from a 20 V contract earlier was accepted at 15 V. Fixed on k2/limfix-cut (44fd2cd3, ca9ccdd2; host tests only, not verified on hardware): the forged list always ends before the first object over the limit, so no 0 mA placeholder is ever offered and there is no 20 V / 0 mA step (here 5/9/15 V at once). APDOs after the cut are lost for that limit. Mid-list objects cannot be dropped: the sink's Request reaches the charger unchanged and is judged by position. Fixed off works only when the APDOs follow 5 V: otherwise the picker refuses it ("Fixed Off: not on charger") and the limiter stops on its own (`off (not on this charger)`). Replaces the re-offer cut of 0c158287. Open: why this sink prefers 20 V / 0 A over 15 V.

- **PD limiter follow-ups** (2026-11-24, k2/limfix review, not fixed): a Negotiating or Pending timeout falls back to Armed silently (status "armed" while the sink runs an unlimited contract until the next real list); the 20-list budget (`kLimMaxInjections`) spans replugs and renegotiations, so a long session ends the limit ("too many lists"); after a give-up nothing on the UI says Off is needed to hand the sink the real list; a warm K2 reset (flash, watchdog, reboot) while the sink holds a forged list forgets it (RAM only), so Off has nothing to undo and only a replug helps; shell off does not report a reset it could not send (read the `[UI] link reset` log line).

- ~~**PD limiter: a strict charger refuses the re-offered Request, status still "limited"**~~ moved to `## Verified on hardware` (fixed `f19e335b`, `1593dc01`; verified 2026-11-25 on `1.2.0-428-d29d9c9d`).

- **Inline sniffer misses frames, Diag latches on them** (2026-11-24, 1.2.0-250; Baseus 140W -> cable -> K2 -> OnePlus 15 plugged straight into the K2, PPS 5-11 V up to ~9.5 V 5 A; `runs/op15-pps-2026-11-24/trace-live.txt`, `seq.txt`). The phone charged normally the whole time; the K2's capture did not keep up:
  - **Missed PPS Requests**: up to 8 phone-side MessageID gaps (some fall on resets). Note: most "Accept with no Request" in the log are answers to the phone's Soft_Reset (each attach: Discover_Identity, Data_Reset, Soft_Reset, Accept), not misses.
  - **Missed Accepts**: 4 PS_RDY with a Request but no Accept before them (191 Requests, 190 Accepts, 187 PS_RDY, no Reject).
  - **Missed source side**: a burst of 4 Requests (ids 7, 0, 1, 2) where the K2 saw the phone's Requests and the phone's GoodCRCs to the charger's messages, but none of the charger's GoodCRC / Accept / PS_RDY, until the 5th Request's Accept.
  - **Not CPU**: at the confirmed miss (Request PPS 8.72 V) service() latency was 1.34 ms and the frames after the lost Accept (the phone's GoodCRC for it, then PS_RDY) were captured; an RX FIFO overflow loses the tail, not one frame in the middle. Misses are mostly charger-side (MessageID gaps: about 36 of 520 charger messages vs 8 of 235 phone messages, attach resets included), so the FUSB302 did not decode the far end's frame (a bad-CRC frame is dropped with no interrupt). Next: a scope or a second sniffer on CC at the K2, and the charger-side vs phone-side miss rate with the K2 at the charger end.
  - **Ends swapped (K2 at the charger, cable to the phone), same session**: the K2 latched inline on CC2 (MEAS_CC2, BC_LVL flipping 1/3) and captured no PD frame at all, not even the phone's periodic PPS Requests, while VBUS sat at 8.5-8.7 V with the phone drawing 3.9-4.8 A (a PPS contract it never saw). Blind for the whole attach, not a dropped frame: the CC it listens on or the receiver setup in this orientation is the first suspect. Trace: the blind attach scanned CC2 at BC_LVL 1 (an Ra-like 200-660 mV, not the 3 A Rp-over-Rd level the working CC line read) and through the 5 V -> 8 V PPS step showed no Rx, no RxBad and no STATUS0 ACTIVITY on CC2: the BMC was on the other line. Partial: d5972123, 5841d8a5 (not verified on hardware): the scan picks the line by DC levels only and nothing moved it once VBUS was up; a passive K2 with VBUS up and no frame decoded now moves the receiver (MEAS/RX only) to the other line (1 s, 1 s, 3 s, then every 11 s; 4 moves at 5 V; a decoded frame keeps the line for the attach), log `[PD] Listen CCx -> CCy`. Check: both plug flips at both ends decode the PPS Requests; if the K2 still hears nothing on either line, the receiver setup is the cause.
  - **Diag**: showed "No accept" and kept it after later Requests were accepted; briefly showed "No GoodCRC" (likely that burst). A frame the sniffer missed must not become a verdict: a later Accept / PS_RDY (or the partner's GoodCRC to a message we did not see) clears it, and a miss is reported as a capture gap, not a protocol fault. Done: a6dbe27a, 4d8e5f90 (host tests; not verified on hardware): a GoodCRC to no decoded frame, or the sender's next MessageID, counts a capture gap (Info, "Capture gap"); no NoAccept / NoPsRdy / NoGoodCrc verdict spans one; the sink's GoodCRC after a Request stands for the Accept, then the PS_RDY; a retried frame left without GoodCRC stays NoGoodCrc.
  - Tool: `pd_trace.py live` printed every record with one frozen timestamp (4153787.251 ms, +0.000) after a "records lost" wrap, so the log has no timing. Fixed: 283a9661 (host test; not verified on hardware): the device ring clamped every stamp to the last one after a quiet over 2^31 us (35.8 min); the tool was right.
- **Inline: the charger's 5 A offer varies per attach** (same session and setup, cable between the Baseus and the K2): 7 caps lists with 3 A (fixed 20 V and both PPS ranges), 10 with 20 V 5 A / PPS 5 A, with no change of cable; the phone took 5 A every time it was offered. Cause not established (cable read by the charger through the passive K2 path is the first suspect).

- **Rail flips in the two side rotations** (2026-11-23, v1.2.0-192, user): the fixed rail order holds top/bottom, but left/right
  still flips. Fixed in k2/ui-native (ab89ae9d): both side rails read bottom-up (`rail_text_dir`), so rotation 2 has its title
  at the bottom like rotation 0; the button strip keeps `panel_text_dir`. Host tests `test_ui_layout` (side rails read alike),
  `test_ui_rotation` (a turned Ui draws the rail of a fresh one), `test_ui_capture`. Not verified on hardware. Verify: rotations
  0 and 2, the rail title at the bottom, cells reading upward.
- **Pills squeezed in landscape** (2026-11-23, user): chips (Charger tab hero PD3.x/EPR/PPS, Lines tags, verdict chips), the
  Numbers V/A/W badges and the toast lost rows and edges in rotations 1 and 3. Fixed in k2/ui-native (69cb1bc8, ce87a3e4,
  d6d8f348, 48b14a4a): `draw_pill_box` draws every pill at native size from its mapped origin (the toast centred, hanging from its band
  top); `erase_toast` and `kit::erase_chips` wipe the rows a native pill hangs below its mapped box. Host tests `test_kit`, `test_ui_rotation`,
  `test_ui_memory`, `test_ui_charger_test`. Not verified on hardware. Verify: rotations 1 and 3, chips and badges with four
  whole edges, a toast that clears without a red line under it (Memory page at low space).
- **LOG stamp cross glitched** (2026-11-23, user): the 16 px cross sampled to 12 px on one side only. Fixed in k2/ui-native
  (37ce915a): a 12 px mark is the icon table's glyph; smaller marks sample symmetrically; the label-less verdict cell stays
  native. Host tests `test_kit`, `test_ui_widgets`. Not verified on hardware. Verify: Log place, the stamp's X in 4 rotations.
- **Lines alignment** (2026-11-23, audit): VREF ended one cell short (the two-byte degree sign counted as two cells), the bars
  ended at x198 against the values' x202, and landscape leader dots came out 2 or 3 px wide. Fixed in k2/ui-native (12474667,
  82312fcb, 9156320a). Not verified on hardware. Open: in rotations 1 and 3 a right-aligned field starts at its mapped origin at
  native width, so values end about 15 px short of the stretched bars (217 against 232; kit-wide). Route: shift a right-aligned
  field's logical origin as the RowList tail does (`tail_origin`, kit_hot.cpp), so the ground holes stay consistent.
- **Battery rows mixed icons** (2026-11-23, user): the settings rows, Saved runs and Share had no marker. Fixed in k2/ui-native
  (5ff1c12e): Plug, Meter, Clock, Report, Phone. Superseded on k2/battfix (fd665c40): all Battery rows marker-less (user: icons
  "not needed at all"), Clock icon deleted. Host test `test_ui_battery`. Not verified on hardware.
- **PC-link socket icon too dim on the rail** (2026-11-23, user): brightened from `kInk3` to `kInk2` (`src/ui/kit_hot.cpp`), along with bezel-pinned telemetry rail and link icon across all 4 rotations (`include/k2/ui/ui_layout.hpp`, `src/ui/ui_layout.cpp`). Host-tested (`test_kit`, `test_ui_layout`, `test_ui_rotation`, `test_ui_capture`, `test_ui_extremes`); not verified on hardware. Verify: plug into a dumb charger/PC power port (Power state) across all 4 rotations; socket icon is readable and the rail/icon stay pinned to the physical bezel ends.

Open defects, newest first. A row leaves this list when its fix is merged and seen on hardware.

- **Phone sweep depth high window & fine-point accounting** (2026-11-24; fixed in `f317769f`, `k2/fix-sweep`; Anker IQ3 `PPS 3.3-16 V 3 A` Phone-depth Deep run **verified on hardware** `1.3.0-211-417890e5`, `runs/hw-bugfix-sweep`, Card #23 49/49 steps; discharged 2S phone `13.0 -> 13.1 V` capture still pending):
  (1) `ctsweep::kWinMv[1]` lowered from `{14000, 19000}` to `{12500, 19000}` mV (`include/k2/chargertest/sweep.hpp`) so discharged 2S 2:1 PPS charging (`13.00 -> 13.10 V`) sweeps at 20 mV (`606 <= 640` pts on 3.3-21 V APDO; pending live discharged OnePlus 15 verification).
  (2) `plan_total()` (`src/chargertest/sweep.cpp`) now tracks 100 mV record cells against `kMaxPoints` (`640`) separately from measured points.
  (3) `sweep_point()` / `sweep_close()` / `View::apdo()` accumulate off-grid 20 mV extrema via `Runner::sweep_off_` / `ctsweep::merge_extrema()`, guard `kMoveSweep | kMoveLast` on `Plan::has_coarse()`, and preserve `Refiner` (`sweep_ref_`) folds even when `sum.fold_mv == 0` on the 100 mV grid (`test_sweep`, `test_charger_test`).

- **Inline phone after a K2 re-read: Graphs "VBUS lost", LOG "Link unstable, K2 is the sink"** (2026-11-23, v1.2.0-222,
  charger asleep -> `pd-reread` -> Pixel on PPS behind the K2). Cause: CC never detaches, so the diagnosis kept the K2's own
  5 V sink session under the phone: its sink role stuck (`s.active`) and the phone's plug-in sag to 3.4 V on the K2's
  contract counted as VBUS lost (not the Rd release). Fixed in k2/inline-readouts (c9f1d5e7): the inline latch's Link record
  ends the K2's sink session and opens the device's, keeping the offer and a negotiation already started
  (`test_pd_diag` inline cases). Not verified on hardware. Verify: the same sequence; LOG shows the phone (no "K2 is the
  sink", no "unstable"), Graphs no "VBUS lost".
- **Lines D+/D- row showed the PD summary** ("PD 3.x 105W", same setup): the row printed the verdict's detail pill. Fixed in
  k2/inline-readouts (5f6c7436): the row shows `fastcharge::lines()`, the pair classified with PD left out (QC, DCP, Apple,
  USB data, none); the chips keep the PD summary. Not verified on hardware. Verify: Lines with the phone on PPS reads
  "USB data" or "none" there.

- **Black band left over the page after a toast** (2026-11-23, v1.2.0-196, user): on Who's attached > Charger (button strip at
  the top) the survey toasts ("Reading charger n/m", the summary) left a black band across the body. Cause: a toast that was
  cleared or replaced by a shorter one erased its band and nothing repainted the rows under it; screenshots hide it (capture
  repaints everything). Fixed in k2/toast-erase (3ce05955): `Ui::restore_under_toast` repaints the page, static chrome included,
  for every page; host test `test_ui_toast_erase` (pixels, 12 pages, 4 rotations). The host did NOT reproduce the Charger-tab
  survey itself (its toasts, with or without live values, left a clean page on the old code too); what reproduced was a toast
  cleared by its page, a toast replaced by a shorter one, and the static chrome of Lines after a lapse. Cost: a shrink or clear
  repaints the page like a page entry (about 56k px in 4 ticks on the Charger tab). Not verified on hardware. Verify: Read
  charger on the Charger tab in two rotations (strip at top and bottom); no black band, no lingering pill, no visible flash.

- **PD limit pick did not apply on a live contract** (2026-11-23, Anker 100W -> K2 -> phone): a level picked with the phone
  already in a contract needed a replug. Fixed in k2/pd-limit-fixes (reset first, unseeded arm, sniffer cleared on detach), host
  tests only; the cause is not proven on hardware. Verify: arm 15 W from the picker with the phone attached, OK twice.
- **Vendor database follow-ups** (2026-11-23): VID 0x0716 (this K2's own, Oxus Research on the USB-IF list) is left unlabeled;
  `rl::vendor_oem_name` is a separate table. Done: cable names are "<Brand> <W>W" (c23154ac), SVID names come from the one table
  (5f5f3f8c). Names are shortenings of the USB-IF registrant, never a brand (user 2026-11-23), enforced by
  `gen_vendors.derives` on every generation (bc288c9e): 0x2B01 CUKTECH->ZIMI, 0x1A86 WCH->QINHENG, 0x0DBF JPC->JESS,
  0x05BE TE CONN->TYCO; 0 B text. SVID 0x2E87 (Injoinic) now reads "Injoinic PD" in
  `protocol_name` (was the "Cuktech PD" swap). Not verified on the K2. 106 Asian cable makers, connector and wire
  houses added (k2/cable-vids). Verified 2026-11-23 (user, K2 1.2.0-100): the cable with ID header VID 0x2CA1 reads
  "Veetone". SVID 0x8087 on a cable with VID 0000 is Thunderbolt mode support, not a maker (SVID table).

- **USB 3.2 Gen 2x1 (10 Gbps) / USB4 pass-through cold-attach failure — hardware limit, not firmware** (2026-11-22,
  AMD USB4 `0000:c5:00.3` / `Bus 005` + `Bus 006`, 5 cm cable + Samsung PSSD T7 `04e8:4001`, plus ASMedia `246x` /
  XFANIC USB4 dock, `runs/usb4-2026-11-22/`). Direct `5 cm cable -> T7` holds 10.0 Gb/s with zero errors. Through the
  K2 on cold attach (no side HID), SuperSpeed Gen 2 drops into `SS.Inactive` (`0xa4002c0` / `0xb0202a0`) and fails warm
  reset (`0x2802a0`); the T7's USB2 fallback (`usb5-port1` `0x6e1`) then drops mid-reset (`0x6f1 -> 0x2202a0`) while
  `usb6-port1` is still cycling `SS.Inactive`, leaving the T7 unenumerated (`~287 mA`, `D+/D- = 0 V`) until VBUS is
  cut. 2026-11-22 night: a USB-C continuity tester through the K2 reads the SuperSpeed contacts at pins 10/11 of both rows
  open in both orientations (TX1 in one), with every SuperSpeed pin lit on the cable alone: damaged connector contacts on
  this unit's bottom receptacle: pulling the inserted cable sideways makes the open pins conduct (2026-11-23). Fix is a
  connector replacement; no firmware route. Ruled out as a firmware bug: (a) once SuperSpeed trained, a 16-config automated sweep toggling `PB13`, `PB15`,
  `FUSB302`/`PC13-15`, `dpdm`/`dpsniff`, global `2 MHz` vs `50 MHz` slew, `LCD/PWM`, `load`, and `ADC`/`INA226` passed
  16/16 consecutive `usb5/6/authorized 0->1` warm resets at `10.0 Gb/s` (`uas`, 0 `SS.Inactive`, 0 drops), including
  full Open-K2 default; (b) cold-boot failures reproduce identically in bootloader DFU, a pure `wfi` idle binary, and an
  all-peripherals-off build. Side note: holding `+` occasionally helped even in the `wfi`/all-off builds because `+`
  is galvanically coupled to `CC2` (~5.2 kOhm hardware `Rd`, `docs/K2_PORTS_SPEC.md`), altering plug-in attach timing
  independently of firmware.

- **A legacy-only run (USB-A port, no PD) fails a PD row and a red Xiaomi "auth"** (2026-11-21, 1.1.0-217-53dee143,
  UGREEN 65 W USB-A port through an A-to-C cable, Deep full run, `runs/hw-2026-11-21/153343-ugreen-deep/`). The preflight
  said "no PD source capabilities after a rescan: legacy-only run", yet the PD unit planned a row that ended
  `FAIL no PD after re-attach` and the Xiaomi row shows a red "auth" cell; on a port with no PD both should be a dim
  skip. `ct_start.py` then died reading the summary: `FrameError: charger-test row contradicts negotiated wire revision`
  (`k2_remote.py:1627`). The legacy units themselves were right: FCP 9/12 V, AFC 9/12 V, QC2 5/9/12 V, QC3 5-12-5 V,
  QC3B 5/12 V pass; SCP 10 V / 4.5 V "acked, no change"; VOOC, VIVO, UFCS, QC3+ no reply.
  **Fixed on host, not verified on hardware** (k2/ct-legacy-only; seen again 2026-11-23, 1.2.0-116, USB-A port, A-to-C cable,
  `runs/ct-usba-2026-11-23/rec1/`, row 22): the Xiaomi chain row stayed Pending through the no-caps re-plan and failed
  NoReattach; it now skips "no offer" with the other PD rows. `decode_charger_test` reports a ran-row/wire contradiction as a
  `warnings` entry instead of raising (the JS decoder, `tools/web/k2proto.js` and `k2.html`, still raises). Verify: a legacy-only
  run on a USB-A port ends with no PD row red, and `ct_start.py` reads the summary.
- **The first unit detach waits 10 s on a USB-A port** (2026-11-23, same run: later detaches took ~1.5 s). Fixed on host, not
  verified on hardware: with no source list ever heard and VBUS at 5 V at every sample of the detach, the first detach uses
  `kDetachQuickMs` too (host 2.1 s from START, was at least 10 s). Verify: A-port run, the first Rd off to attach about 1.5 s;
  a C charger without PD that drops VBUS slowly still waits (a drop later than 1.5 s with no sample off 5 V would be missed).
- **A source whose D+/D- read open gave one "no reply" per protocol** (2026-11-23, `runs/ct-usba-2026-11-23/rec1`: `dcp check ...
  result=1 (open)`, every D+/D- row failed; the flipped plug in `rec2-flipped` read short and QC2/QC3/UFCS passed). Fixed on
  host, not verified on hardware (k2/dpdm-open): on a source that never spoke PD, an open reading plus one silent D+/D- unit (the
  confirming attempt) turns the remaining D+/D- units into one reason, `LinesOpen` (wire id 54; schema 1 maps it to Request).
  Cell/card "lines open", Results fold "No D+/D-", footer "Open: flip or data cable", `k2_remote`/`ct_start` summary, JSON
  `"dpdm": "open"|"short"|"unknown"` (run-selected word bits 30..31; older firmware sends 0 = unknown). A PD source and a short reading are unchanged. Verify: A-to-C
  on a USB-A port with the plug the open way round: units end "lines open", footer names flip or data-less cable; flipped, the
  protocols run.
- **Back-to-back screenshots stall a charger-test run** (2026-11-21, 1.1.0-217-53dee143, Baseus 140 W). With
  `k2_remote.py screenshot` every ~0.65 s (each ~450 ms on the device) a Medium run sat after `Verify 5V` for ~7 min and
  went on within a second of the loop stopping (`runs/hw-2026-11-21/152248-qc2-fast2/`); one every ~3 s is harmless.
  Something in the step start waits for a quiet the screenshot keeps resetting; a run should never wait on the shell.

- ~~**b4d5ed89 (live-VBUS attach / inline release) breaks charger-test runs**~~ fixed in 8c7a981b, seen on hardware (2026-11-21, Baseus 140 W, nothing behind the
  K2; `runs/hw-2026-11-21/150819-deep-b4d5/`). A Deep run stopped at the PPS 5-11 V sweep (5.8 V Request accepted, no
  PS_RDY yet) with `FAIL load attached`, the rest skipped "load attached", `Sink downstream (inline=1 far request=0)`.
  Also on that build a START against the Baseus with its output off (it needs Rd to turn on) gave "no PD source
  capabilities after a rescan: legacy-only run". The same runs on 53dee143 (without b4d5ed89) woke the charger and passed
  32/0 (Deep) and 26/0 (Medium).
  **Fixed on host, not verified on hardware:** `b4d5ed89` switched `Ui::tick()` (`src/ui/ui_hot.cpp`) from the 128-sample
  `pm_avg.current_ma` to unfiltered single-sample `power::read_raw()` while `transcap::arm()` runs INA226 in 1-avg 140 us
  mode (`kIna226Fast`), so a single transient sample > 50 mA (150 uV) latched `inline_` on `439886 ms`. Added a 5-sample
  sliding median by magnitude (`pd::CurrentSpikeFilter`) before `LinkInput::current_ma` (rejects up to 2-tick spikes while
  passing boot tick 1 and dropping to 0 in 3 ticks on unplug). Note on `150305-deep-b4d5`: that capture started with
  `vbus=5010 mV`, `cc1=3313 mV`, `dp=2695/dm=2700` (same as `145031-deep-b4d9` before `b4d5ed89`), whereas dark-port
  `START` (`vbus < 4500 mV`) is unchanged and regression-tested with an inrush spike (`test_pd_link`,
  `test_ui_charger_test`). Needs hardware run on Baseus 140 W.
  **Hardware 2026-11-21 (1.1.0-226-8c7a981b, Joyroom 65 W, PPS 3.3-11 V / 3.3-21 V):** `tools/ct_soak.py` 2 Deep runs
  (pd, pd-low, qc2, both orders) 26 pass / 0 fail each through every PPS sweep, no "load attached", no reboot, stack low
  16392 B; 3 Medium runs over random unit subsets 0 fail (`runs/soak-1121-164810/`, `runs/soak-1121-165751/`). Baseus
  140 W, same build, output dark at START (VBUS 0 V, a 20 V / 5 A cable so EPR skipped): 2 Deep runs 24 pass / 0 fail,
  START woke the charger with Rd, every PPS sweep clean (`runs/soak-1121-172629/`). Inline latch on
  the same build (Joyroom 65 W on the bottom port, a phone on the top port charging at ~9 V 1.3 A): latched "sink request",
  START refused "load attached, latched by sink request"; after a K2 reboot under that load it latched "load" (the current
  path through the filter) by 6 s after boot, and START refused again. Phone unplugged: the latch was clear at the first read
  (~3 s later; CC2 back at open Rp 3.3 V, VBUS dark) and a START woke the Joyroom and ran (Light, pd: 1 pass, 0 fail).

- ~~**`make gate` fails at the tests on public since 3614728f** (2026-11-21, host).~~ Fixed in fb3f086f: the toast is re-raised only
  after a slice that covered it (Results scroll 49.5k px); Ripple/Connection/Diagnosis budgets re-measured. Host only. `test_ui_perf.cpp:516` (worst scroll over
  53600) and `test_ui_overdraw.cpp:227` (6 full-paint budgets) fail from 3614728f (place scrollbar to the bottom, toast
  above the scroll); b4d92f10 (Ripple native pixels) adds 2 more overdraw fails. 949c134c and earlier pass.

- **QC2 Deep testing animation does not advance to the next voltage badge** (2026-11-21, user hardware report). During a
  Deep charger test, QC2 changes VBUS voltage through its levels, but the Running-grid highlight/outline stays stuck on
  the first voltage badge instead of advancing to the active voltage badge.
  Not reproduced on the host (2026-11-21): a Medium and a Deep plan with VBUS following each Request put the dot on the
  5 / 9 / 12 V cells in turn; QC2 opens no paint-block window. Regression test 82910f13 (`test_ui_charger_test`).
  Hardware 2026-11-21 (1.1.0-217-53dee143, Baseus 140 W, Deep `pd,qc2,pd-low`, `runs/hw-2026-11-21/151301-deep-mine/`):
  QC2 5/9/12 V pass and the running outline moved 5 V -> 12 V with 5 V and 9 V filled green (screenshots every ~3 s, so the
  ~1 s 9 V step was not caught on its own). Not reproduced; the UGREEN 65 W USB-A port (Deep, same build, `153343-ugreen-deep`) showed the same: the outline went
  5 V -> 12 V on QC2 and followed QC3 5 -> 9 -> 12 -> 9 -> 5 V; the UGREEN USB-C port (`153757-ugreen-c-deep`) caught the outline on QC2 9 V.
  **A second cause on PD chargers found 2026-11-23** (Baseus 140 W, user photos; capture in `runs/qc2-baseus-2026-11-23/`); the
  USB-A sightings above (no PD, so no spec stage) stay open.
  The PD spec stage sweeps the PPS / AVS APDOs and fixed levels once the PD unit has run, and `Runner::next()` has by then put
  `index()` on the first Pending row of the next unit (QC2 5 V). The Running header (family, name, "target 5V"), the gauge
  target and the grid outline all read `index()`, so the QC2 badge was lit while the voltage swept. The counter was
  not wrong: 29/54 counts non-Skip rows (29 PD rows done, 25 QC2 / QC3 / UFCS rows still Pending); those 25 later skipped
  ("request failed"), so the run ended 29 pass / 42 skip of 71.
  Fix 7d7517fc, **partly verified on hardware 2026-11-23** (1.2.0-116-0d39b5c6, Baseus 140 W over a 3 A cable, Deep,
  `runs/ct-sweep-label-hw/`): through the spec stage the header read "PD 5V", "PD 15V", "PPS 5V" (USB PD), the outline sat
  on the PD chips and the PPS 5-21V row, the counter held at 30/55, and QC2 5V was named only after the stage. AVS, EPR
  and Hard Reset points not seen (no AVS offered; EPR blocked by the 3 A cable). `pdspec::Engine::point()` -> `Runner::spec_point()`; in the Spec state the page names the
  engine's point ("PPS 8.02V", "AVS 21V", "PD 9V", "Hard Reset"), its target and gauge follow it, and the outline sits on the
  matching chip of the compact PD row (`test_ui_charger_test` spec-stage walk, `test_charger_test`, `test_step_label`).
  Host walk reaches SPR and EPR AVS and fixed 28 V points (every tick checked) and the first tick after the stage.
  Follow-ups (host only, not verified on hardware): f2601bf1 names the SVOOC ceiling stage ("SVOOC ceiling") and the
  identity-probe window ("Charger ID") instead of the next unit, and a Hard Reset point keeps the grid window where the
  previous point had it; 1ed2c4a9 adds `0x0B` req `[10]` (now: interlude, spec point, name) that `k2_remote --json
  charger-test status/view` and the web page attach as `now` (an older firmware omits it); the web grid shows no running
  dot while a stage runs. runev Resume/Suspend/RowStart still record the row index.

- **PPS Deep range label disagrees with the range being tested** (2026-11-21, user hardware report). The UI displays a
  `5V-21V` PPS range while the engine is visibly stepping through a `3.3V-5V` range (check APDO min/max formatting vs
  sweep target bounds).
  Host check 2026-11-21: label, live range and swept points agree on one- and two-APDO lists (3.3-21V; 3.3-11V + 3.3-21V;
  3.3-5.9V + 5-21V). Found and fixed on the way (98068797, host-tested): the Running header name cell clipped the low part
  "PPS 3.3-4.9V" to "PPS 3.3-...", so only the 5-21V part showed a readable range. Hardware 2026-11-21 (same run): this Baseus port offers
  PPS 5-11 V and 5-21 V (no 3.3 V APDO); walks 13->21->13->9->5 V and the 5..21 V sweep ran under the "PPS 5-21V" chip
  and header, no mismatch. The UGREEN 65 W USB-C port (PPS 5-11 V, 5-21 V, SPR AVS 9-20 V;
  `153757-ugreen-c-deep`, 30 pass / 0 fail) matched too. Joyroom 65 W (PPS 3.3-11 V 5 A, 3.3-21 V 3 A), 2026-11-21: on b4d5ed89 the
  low part's header reads "PPS 3.3-..." (`155748-joyroom-low-old/sheet.png`); on 53dee143 (98068797) it reads
  "PPS 3.3-4.9V" with the grid chip on the swept APDO, Deep run 26 pass / 0 fail (`154914-joyroom-deep/sheet-low*.png`).
  Fixed and seen on hardware; leaves this list when 98068797 is merged. Side note from the same frames: the first sweep
  point shows a red "+1.8 V" error for ~1 s while VBUS is still at 5.1 V (the step down from the 5 V return), then passes.

- **`K2_PDSTRESS=1` does not pass the gate: `ChargerTestSession::poll` needs 1056 B of stack** (2026-11-14, found on
  k2/bugbatch; pre-existing: the base tree gives the same warning). The PD Stress build pulls more inlined code into
  `poll`, over `FRAME_MAX` (1024 B), so `-Wstack-usage` fails `make gate K2_PDSTRESS=1`; the default build is not
  affected. Fix with the tool's return: split the frame (a `noinline` helper for the stress branch), then the PD Stress
  row above can be validated.

- ~~**The Bench K2 row says "HID on / WebUSB on / HID off"**~~ obsolete 2026-11-21: the page ring replaced the Bench, so no screen shows that row (`bench::row` is called only from tests).

- **`test_ui_mockup` renders before the budgeted paint has settled** (2026-11-14, host tool). Its `render()` ticks twice
  and dumps, so pages that paint over several passes come out partial (`home_diag_*`, the USB link page with leftover
  rows). The new `*_after` renders settle on `Ui::painting()`; the others still need the same loop.

- **VOOC wake burst blocks the main loop 24 ms** (2026-11-12, k2/svooc-trigger; known, left as is by decision). The
  guarded SuperVOOC trigger (`src/fastcharge/svooc_trig.cpp` `wake()`) plays the 80 x 300 us D+ burst through
  `dpdm::play`, unmasked but blocking, the same as the engine's `vooc_wake()` (`src/fastcharge/fc_engine.cpp`). For
  those 24 ms nothing calls `fusb302::service()`, the guards do not sample and the LCD idle hook does not run, against
  the "never block the main loop over ~1 ms" rule. It runs only at the start of a try (up to 3 per run), with D- released
  and VBUS at 5 V. A fix would play the burst from a timer or as main-loop steps.

- **PD Stress "softreset" unplugs the charger** (2026-11-12, Xiaomi 20K bank on 1.0.0-670; parked with the tool, which is
  compiled out by default since the same day: `K2_PDSTRESS=0`). `fusb302::sink_soft_reset()` -> `Sink::soft_reset()` queues
  the Soft_Reset and sets the sink Idle, not held, at once. The demand block in `fusb302::service()` then sees no
  operation: `g_tx_allowed` drops in the same tick, so `transmit()` refuses the queued Soft_Reset (no Reset/TX record in
  the Black Box), and `kCrcLingerMs` (300 ms) later the Rd gate takes Rd off (`SWITCHES0 <= 0x08`); the source sees a
  detach and cuts VBUS. Black Box `runs/ps-review/xiaomi-full/bb.txt` at 796321 ms. Fix when the tool comes back: count
  the sink's soft-reset wait (`sr_wait_`, 400 ms to the new caps) as in flight in that demand, with a host test that
  the TX goes out and Rd stays. The unit hold's Soft_Reset (`fusb302.cpp` unit hold) keeps its own Rd and is not
  affected.
  **Fixed on k2/bugbatch (bcc533f9), host-tested, not seen on hardware:** `Sink::soft_reset_pending()` (`sr_wait_`, or
  the Get_Source_Cap fallback still waiting for its answer) counts as in flight in the demand, so the TX keeps its
  permission and Rd stays (`test_stress_soft_reset_goes_out_and_keeps_rd_when_the_source_answers`,
  `test_stress_soft_reset_to_a_silent_source_asks_for_the_caps_with_rd_kept`). Validate (hardware, a `K2_PDSTRESS=1`
  build, which first needs the frame fix below): the softreset sequence on the Xiaomi 20K bank keeps VBUS, and the Black
  Box shows the Soft_Reset TX and the new caps.

- ~~**The D+/D- passive idle put QC chargers into HVDCP and let VBUS jump to 12 V**~~ closed 2026-11-14 (2026-11-11, CUKTECH 10 GaN 120W
  USB-A; fixed in 872baa31, host-tested; `tests/test_dpdm.cpp`, `tests/test_fastcharge_classify.cpp`
  `test_floating_short_needs_the_active_check`): the idle drove both lines to 0.6 V, the HVDCP entry level and the QC2
  12 V code; a shell `dm 0`, 200 ms, `dm 0.6 confirm` took VBUS 5.1 -> 11.75 V, and after a charger-test run VBUS sat
  at 12.13 V for ~40 s. The idle now releases both lines (CHARGER_QUIRKS `idle-0.6V-enters-hvdcp`). Validate
  (hardware): on the CUKTECH USB-A port, boot shows `[FC] idle dp=hiz dm=hiz mismatch=0x0` and VBUS stays ~5.1 V for
  minutes; `dm 0`, 200 ms, `dm hiz` keeps 5.1 V; after a charger-test run VBUS returns to 5 V; the QC2/QC3 units pass;
  the Lines page shows what a released pair reads alone and on a DCP / Apple / QC charger.
  **Hardware 2026-11-11, 1.0.0-564-eb320818, CUKTECH USB-A:** `dm 0`, 200 ms, `dm hiz` kept VBUS at 5.12 V (old idle:
  11.75 V); the K2-started QC run (self-powered) passed QC2 5/9/12 V, QC3 5→12→5 V, QC3B 5/12 V, UFCS 5/8/11/5 V
  (15 pass, 0 fail), VBUS back at 5.12 V after it. The released pair reads the port's own 2.70/2.68 V divider
  (`APPLE 2.4A`).
  **Hardware 2026-11-14, 1.0.2-3-8fbf3624, OnePlus SVOOC charger** (`runs/dpdm-svooc/RESULT.md`): `[FC] idle dp=hiz
  dm=hiz mismatch=0x0` logged (every 10 s); `dm 0`, 200 ms, `dm hiz` kept VBUS at 5.02 V; VBUS 5.024-5.025 V for
  3 min (18 polls); the released pair reads D+ 34 mV, D- 32 mV on this charger.
  **Hardware 2026-11-14, Anker IQ4** (`runs/dpdm-svooc/iq4-qc.txt`): QC2 5/9/12 V and QC3 5→12→5 V pass (10 pass,
  0 fail), D+/D- at hiz throughout, VBUS back at 5 V; the full default run on 1.0.2-19-bb1a3234 passes QC2/QC3 again
  (`runs/ct-merge/ct-iq4.log`). Closed.
  Evidence `runs/2026-11-11-idle-dpdm-hw/` (integ worktree).

- **`[LINK]` verdict undercounts the caps during a long repaint** (2026-11-11, found by the host world replay on
  k2/pd-replay, not on hardware): when the attach and the caps decode both land inside one long Home repaint, the verdict
  reports `verdict_caps=0` while the driver decoded `caps=1`; the verdict itself is still `present`. Repro:
  `K2_WORLD_ONLY=late-attach-cycles:rise420.8:Home ./host-build/test_world_replay` (and `h-side-inline:rise2538.6:Home`).
  Part of the repaint rework.
- **SCP 10 V takes the K2 down on the Anker IQ4** (2026-11-11, self-powered full charger test on 1.0.0-524-7c035f66):
  SCP 5 V passed (`detected`); the SCP 10 V 2.25 A step took the K2 down three times, so the reboot budget skipped the
  rest of SCP (`rebooted 3x`) and the run finished (`resumed 2`). Cause, seen with the K2 on PC power (`--units scp`,
  `runs/2026-11-11-iq4-scp/`): the IQ4 does not follow SCP 10 V (row timeout at 5.0 V), then cuts VBUS to 0 for ~70 ms
  and restarts PD (CHARGER_QUIRKS `output-reset-after-unanswered-scp`). The charger's behaviour, handled by the budget;
  parked by the user. On 1.0.0-594 (PC-powered full run) SCP 10 / 12 V were skipped `PD active: use QC port`, so no cut.
- ~~**FCP 12 V not released on the IQ4**~~ closed 2026-11-21 (2026-11-11, seen once, PC-powered `--units fcp,scp`: VBUS stayed at 12.1 V after the D+/D- reset). Not seen again after the D+/D- idle fix: FCP 5/9/12 V passed and the run went on to SCP on the IQ4 on 2026-11-14 (`runs/ct-merge/ct-iq4.log`).
- ~~**QC2 / QC3 fail on the IQ4 above 5 V**~~ fixed by the D+/D- idle fix (k2/idle-dpdm): on 1.0.0-594 (PC-powered,
  `runs/2026-11-11-iq4-idle/`) `--units qc2,qc3,fcp` 13 pass / 0 fail, and the full run 27 pass / 4 fail / 26 skip with
  QC2 5/9/12 V, QC3 5→12→5 V, QC3B 5/12 V all pass. History: (2026-11-11 self-powered full run: QC2 9 V `voltage not reached`, QC3
  `timeout`), although QC2 12.1 V and QC3 11.8 V passed on 2026-11-04 (5c548f7). A state left by the vendor units or a
  regression. `--units qc2,qc3` alone (PC-powered, run 4, `runs/2026-11-11-iq4-scp/ct_qc.txt`) fails the same way: QC2 9 V
  at 5.10 V, QC3 / QC3B timeout at 5.10 V, so not a leftover state. Next: the same units on another charger that passed QC
  before, to split a firmware regression from an IQ4 change. CUKTECH 10 GaN 120W USB-A (QC2 12.13 V on 2026-11-07),
  2026-11-11 on 1.0.0-524: through the first cable the port held 5.12 V with no load and answered nothing (QC2/QC3 "no
  handshake": D- stayed at D+ 0.65 V, FCP rejected), likely a port or cable state, since another cable restored the
  usual no-load cycling. With that cable no run could start (next bug). `runs/2026-11-11-cuktech-qc/`.
  **Not a K2 regression:** bus-powered (HID off) the same port passed QC2 5/9.10/12.13 V, QC3 5→11.72→5 V, FCP 9.10 V,
  UFCS 5/8/11/5 V on 1.0.0-524 (run 1, `results_bus.json`), as on 2026-11-07. The IQ4 changed, or a state on its side.
  Found on the way: the K2's 0.6 V / 0.6 V passive D+/D- idle enters HVDCP and is the QC2 12 V code; a D- dip then
  raises VBUS to 12 V unrequested (reproduced with `dm 0` for 200 ms: 5.1 → 11.75 V; after the run it sat at 12.13 V
  ~40 s). Fix on k2/idle-dpdm. Possibly the cause of the IQ4 FCP hold above.
- **The charger test cannot start on a USB-A port that cuts its output with no load** (2026-11-11, CUKTECH 120W USB-A,
  HID-powered K2, 1.0.0-524): preflight refuses "load attached" at 0 mA. The port cuts VBUS every ~6.5 s
  (`usb-a-no-load-auto-off`). An attach does not start inline on this base; once the latch was set, each re-attach
  after a cut restarted the 10 s `kInlineQuietMs` window (the port gives ~6 s), and the collapsing VBUS-fed Rp sweeps
  the CC level through the sink band, which read as a far Rd. Fixed in dee4041c, hardware check pending: a cut (VBUS
  below 4.75 V within 3 s of being up) is neither proof nor evidence. The quiet window pauses through a cut or a short
  detach instead of restarting, a far Rd counts only while VBUS is up, and clearing waits 2 s after any pause. Current
  and sink Requests still latch everywhere (zero-TX inline rule kept). The refusal now logs `latched by <cause>`
  (9401cb5d). Same port, separate path: `ct_start.py` refused "VBUS dropped to 4.42 V after the PD rescan" on one
  sample landing in a cut; it now waits for VBUS (76fbc6b5). START itself already tolerated the sag.
  Validate: K2 on PC/HID power, CUKTECH USB-A port, C-to-A cable, nothing behind the K2: `k2_remote state` shows
  inline false within ~20 s and stays false through 5 or more cuts; `tools/ct_start.py --units qc2,qc3` starts (no
  "load attached", no "dropped to"). If refused, quote the `latched by` line. Then a phone behind the K2 on the same
  port: still inline (`latched by load`).
  **Hardware 2026-11-11, 1.0.0-594-cd569683:** inline false in 60 of 60 samples over ~8 cuts; `ct_start.py --units
  qc2,qc3` started from the PC and passed (10 pass, 0 fail; `runs/2026-11-11-integ594-hw/` in the integ worktree).
  **Resolved by policy 2026-11-15 (k2/svooc-120w, host-tested, hardware check pending):** the refusal came back on this
  port with the far-Rd latch. Finding: with the top port empty the K2 reads about 1.75 V on CC2 (its own level, the
  FUSB302 measuring the unused line), and the port's ~7 s no-load cuts kept the latch from clearing
  (`runs/cuktech-usba/cc-flip.txt` in the main checkout: `inline: True inline_cause: far rd` through every cut, VBUS
  5.1 V <-> 2 V, cc2 1.76 V / 3.3 V). The user's decision: the latch keeps only 100 %-certain evidence (a load, a sink's
  Request, a foreign contract); FarRd / Vbus / Rise no longer latch or refuse, and the charger test no longer refuses on
  them. Accepted tradeoff (the user, 2026-11-15): a K2 inserted into a live but silent link (no current, no sink message
  yet) is no longer protected; the START ticket's hint "other port must be empty" is the only reminder (the Review band was dropped 2026-11-21). Validate: this port, C-to-A
  cable, nothing behind the K2: `ct_start.py --units qc2,qc3` starts with no "load attached"; a phone behind the K2
  still latches (`load` / `sink request`).
  Open: the phone-behind negative check.

- **Fast-charge detection says `USB DATA` under a 20 V contract** (2026-11-11, same captures): with the offers missed
  the K2 falls back to the Type-C level. Probably a knock-on of the late attach. Not seen after that fix (10 attaches on
  1.0.0-520-77a384e8, no `USB DATA` while VBUS >= 8 V, `runs/2026-11-11-late-attach/cycles-520/`); the open part is the
  mismatch below. Also seen:
  `k2_remote state` said `USB DATA` while Home said `SVOOC` (the shell must say what the screen says). **Fixed on
  `k2/fc-equal-pair`, hardware check pending:** the shell, remote and heartbeat word (`fastcharge::label()`) and the Home
  row (`home::derive_proto`) now share one rule, `fastcharge::vooc_session_live(verdict, live)`: a live VOOC monitor
  session with a verdict other than `NoInput` reads SVOOC on both (host test
  `test_shell_label_and_home_row_agree_on_a_live_session`). Still open: the Detail / Connection pages take the raw
  `fastcharge::read()` (`src/ui/ui.cpp`, `ctx_.fc`); `fastcharge::label()` there would make every page agree. Validate:
  OP15 on SVOOC, `k2_remote state` and a Home screenshot say the same word.
- **Fast-charge verdict reads `AFC FCP` on an equal steady 0.4 V pair** (2026-11-11, CUKTECH 10 GaN 120W USB-A, no
  load, 1.0.0-564): after shell `dm 0` 200 ms then `dm hiz` the lines read 420 / 387 mV for about 3 s at VBUS 5.12 V and
  the label read `AFC FCP` for about 2 s. Cause: `band_5v` took bucket(D+)=1 with bucket(D-)=0 as AFC/FCP, and the two
  equal lines straddled the 0.3 V bucket edge. **Fixed on `k2/fc-equal-pair`, hardware check pending:**
  `afc_fcp_levels()` refuses an equal pair (also in the 9 V and 12 V bands); an equal 0.6 / 0.6 pair still reads
  `NO QUICK` without the active proof. Validate: on the CUKTECH USB-A port, `dm 0`, 200 ms, `dm hiz`: the label never
  reads `AFC FCP`, and a QC / AFC unit on the desk still detects.
- **Fast-charge verdict flaps during an output sag or cut** (2026-11-11, same port): `APPLE 2.4A` -> `USB DATA` (equal
  ~2 V lines while VBUS is 4.0 .. 4.8 V) -> `NO INPUT` on every ~6.5 s VBUS cut. **Fixed on `k2/fc-equal-pair`, hardware
  check pending:** `SagGuard` holds the last verdict while VBUS is below 4.75 V and for one ring refill after
  (bounded to 400 polls); `NO INPUT` still passes at once. Validate: through three VBUS cuts the label goes `APPLE 2.4A`
  -> `NO INPUT` with no `USB DATA` in between (`k2_remote state` polled every 100 ms); a real USB data device inline
  still reads `USB DATA`.
  **Hardware 1.0.0-594-cd569683 (A-to-C cable, so `cc_source_no_pd` is true; `runs/2026-11-11-integ594-hw/state60.txt`):
  not enough.** At each cut the lines collapsed to an equal ~1.9-2.2 V pair while VBUS was still ~5.0 V (5005 / 1950 /
  1954), the VBUS < 4.75 V trigger came too late, and the hold then kept the wrong `USB DATA` (22 of 60 samples; the
  steady state 5116 / 2699 / 2682 reads `APPLE 2.4A`; no `AFC FCP`). Cause: the mixed 2.7 / 1.95 V window (bucket 7,
  "pulsing") hit the CC data-host tail, and an A-to-C cable's Rp is in the plug of any USB-A charger port, so
  `cc_source_no_pd` is no proof of a data host. **Fixed on `k2/fc-equal-pair`, hardware check pending:**
  (1) `equal_pair_moving()` (a pair that moves together: every sample within 0.2 V, <= 3 stray samples, level >= 0.4 V,
  > 0.2 V change in <= 8 jumps) reads NO QUICK in `classify()` and starts the `SagGuard` hold even at 5.0 V; (2) a steady
  equal pair outside the bias window with `cc_source_no_pd` goes to the passive DCP rule (`DCP 5V`) instead of `USB DATA`;
  (3) `kSagHoldPolls` 250 -> 400 (the observed cut sags about 4 s). Host test: the recorded cut replayed poll by poll
  (`test_cut_replay_never_reads_usb_data_on_an_a_to_c_cable`) never leaves `APPLE 2.4A`; J/K traffic, SE0 and the 0.85 V
  pull-up still read `USB DATA` (`test_equal_pair_is_not_a_data_host_but_real_data_is`). Validate: repeat the 60-sample
  poll on the same port and cable: 0 `USB DATA` samples, `APPLE 2.4A` -> `NO INPUT` at each cut; then a PC port with a
  device behind the K2 (J/K traffic or the 0.7-1.0 V pull-up) still reads `USB DATA`.
  **Hardware 1.0.0-600-0c0eb0ae (same port and cable, PC-powered, `runs/2026-11-11-integ600-hw/`): passes.** 60 s poll,
  346 samples, VBUS sagging to 4.04 V in 166 of them: all `APPLE 2.4A`, 0 `USB DATA` (`cut60.txt`; VBUS never reached 0
  this time, so no `NO INPUT`). `dm 0`, 200 ms, `dm hiz`: VBUS stayed at or below 5.12 V, label `APPLE 2.4A` throughout,
  never `AFC FCP` (`idle_check.txt`). Still open: a real data device behind the K2 reads `USB DATA`, and a QC / AFC unit
  still detects.
- **The recorder stream has no boot id or reset cause** (2026-11-11): two boots in one recording look like one (the
  "Power reads 0" scare). Fixed on `k2/small-fixes`, hardware check pending: a new Boot frame (kind 11: session boot
  counter, CRM reset flags) follows the Hello; `tools/k2_stream.py` prints `BOOT BOUNDARY`, keeps the clock rising,
  tags rows with `boot_index` and judges the device counters per boot. Host: `tests/test_dbg_stream.cpp`,
  `tests/test_k2_stream.py` (`TestBootBoundary`). Validate: one K2 replug (or `reboot`) inside a recording shows two boot
  ids and the reset flags (`k2_stream.py view DIR --kind boot`: `boot #N reset=POR PIN` then `BOOT BOUNDARY`).
  Open: `k2_stream.py record` itself ends when the CDC port vanishes at the replug; the boundary logic runs in whatever
  reader keeps feeding one `Session` across the reboot (a reopening recorder is a follow-up).
- **Twin limiter text with no claimed power** (2026-11-11, twin-observed review): with no claimed source power,
  predict calls a 60 W hub "limited by the cable". The predict rework on `k2/twin-observed` changes this path;
  re-check after its merge.
- **The Black Box saves nothing once the cards fill the volume, and each refusal stalls the loop 41 ms** (2026-11-11,
  1.0.0-570-44e8dcb9, found by `tools/loop_survey.py`: an ~83 ms PD service gap on every page, 0 px painted, twice per
  VBUS cut of the CUKTECH USB-A auto-off port). 61 report cards (cap 64) leave 5 of 90 blocks free; the Black Box keeps
  the 20-block charger-journal reserve, so every capture is refused `Full` (`[BB] saves=0 skipped=N ... last=41ms
  entries=0 free=10240`). `bbstore::append` compresses the capture and walks the volume (`free_blocks()`) before it
  refuses: 41 ms with the loop stopped, two captures (VBUS dip + detach) per cut. (1) The stall: fixed on
  `k2/card-256` (106f33d2), hardware check pending: `append` refuses before it compresses when the reserve cannot be met
  and it has no capture of its own to drop, and `fs::Fs::used_blocks` is cached until the next write, so a refusal reads
  no flash (`tests/test_bbstore.cpp`, `tests/test_bbpersist.cpp`: a refused capture is not retried by later polls).
  Validate: loop_survey on the auto-off port shows no 41 ms pass and `[BB] ... last=` near 0 ms on a refusal.
  **Hardware 1.0.0-606-d3bc07ea (CUKTECH USB-A, cutting): passes.** `[BB] skipped=12..19 last=2-3ms max=3ms`; Home
  PD-service gap max 87 ms -> 8 ms, gaps over 10 ms 8 -> 0 (`runs/loop-survey/v1.0-606-gd3bc07ea/`). (2) The
  space: open, decision pending. A 256 B inline card file does not solve it (64 inline cards still take 54-74 blocks
  after re-tests, the metadata pairs split); the caps sum to 215 of 90 blocks (docs/ARCHITECTURE.md "Volume budget",
  `tests/test_volume_budget.cpp`). Options: several cards per file, or lower caps. Also fixed there: v8/v9 card files
  (212/228 B) were not listed (b4c391fc); `cards list` may show more cards after the update. **That fix has a
  regression on 1.0.0-606:** 69 card files, and the index takes the first 64 in name order, so five of the newest cards
  (high-hex fingerprints) drop out of `cards list`, and three ids (53, 57, 58) are duplicated (they were reused while the old
  files were invisible); `[BB] free=0`. Nothing deleted. **Fixed** (fa248b6f, merged 3df20b8f): the index keeps the 64
  newest stamps and a duplicate number goes to the older card; on 1.0.0-611, 64 cards, no duplicates, #53/#57/#58 kept.
  All cards were then exported (outside the repo) and wiped from the K2 on 2026-11-12.
  `runs/2026-11-11-integ600-hw/cards-{before,after}.txt`. Evidence
  `runs/loop-survey/` (integ worktree).
  **The space, part one: the volume grows from 90 to 145 blocks** (2026-11-12, `k2/fs-grow`, merged 9fcfcc71;
  **grown on hardware, 1.0.0-617:** `[BBSTORE] free=229376` = 112 free blocks, past the old 90; the run's pages and
  the kept pages are byte-identical to the 2026-11-12 snapshot, since only the superblock in blocks 0/1 changed. The
  `[FS] grown` line fell before the start of the log ring the stream reads back. Checks 4 and 5 below are still open). After the legacy wipe, `fs::grow()` proves the 55 pages 0x080E4000..0x080FF800 blank, writes the intent
  `/.grow`, opens that run in the flash guard and runs `lfs_fs_grow`; on any non-blank page it stays at 90 blocks. The
  kept pages 0x080E3800 and 0x080FF800 are refused by every erase and program, the factory wipe included; a power cut
  leaves 90 or 145 blocks, never a format (`tests/test_fs_grow.cpp`: 976 cut points). 64 cards + the 20-block journal
  reserve + 32 Black Box captures fit 145 blocks; every store at its cap still does not (161 blocks before the reserve,
  ARCHITECTURE "Volume budget"). Validate (hardware): (1) the first boot logs `[FS] grown 90 -> 145 blocks used=N`,
  later boots `[FS] mounted blocks=145`, and no `[FS] new volume ... formatted`; on a unit with foreign data in the run
  the boot logs `[FS] grow skipped: 0x080XXXXX not blank` instead and nothing in the run changes; (2) `[BB] free=` grows
  by about 112 KB (55 blocks of 2 KB) against the same boot before the update; (3) `cards list` shows the same cards
  as before; (4) the Black Box saves again (`[BB] saves=` counts up after a VBUS cut, `entries>0`); (5) a factory wipe
  (0x33) leaves the kept pages untouched: `k2_flasher.py backup` before and after, the bytes of 0x080E3800 and
  0x080FF800 match, and the volume comes back at 145 blocks.
  **The space, part two: report cards and Black Box captures move to ring logs** (2026-11-12, `k2/ring-log`, built and
  host-tested only). littlefs keeps 111 blocks (settings, prefs, usbcfg, emk, twins, the charger and PD Stress journals,
  transcap, log snapshot: 98 blocks at every cap, 11 free); the rest of the run holds a 22-sector card ring (reserve 4) at
  0x080EE800 and a 12-sector Black Box ring at 0x080F9800 (resized 2026-11-12, the newest 16 listed) (ARCHITECTURE "Ring logs"). No save erases; ring maintenance
  erases one sector at a time only with no charger test, PD Stress run or port owner and 1 s without PD traffic; a save
  with no room is refused and logged. A 145-block unit (this K2 since 1.0.0-617) moves into the layout once at boot, in
  place: cards and captures are dropped, everything else is kept (`tests/test_fs_migrate.cpp`, a cut every 7th of ~480
  operations plus second cuts; `K2_FULL_SWEEP=1` cuts at every one). Export the cards first (`k2_remote.py cards export`).
  Validate (hardware): (1) the first boot logs `[FS] ring layout move done: ... err=ok` with `passes=1` or `2`, then
  `[FS] mounted blocks=111` and `[RING] cards: live=0 blank=22 dirty=0  bb: live=0 blank=12 dirty=0` (the move
  erases the ring range; only a power cut right after the shrink leaves dirty sectors, erased later while idle); later boots log no move line and `[FS] mounted blocks=111`;
  (2) `usb.cfg`, prefs, orientation, the saved cables (`emarker` library list) and twins are unchanged against a
  `--json` dump taken before the update; (3) a charger test saves its card (`[CARD] save #1 ...`), `cards list` shows it
  after a reboot; delete it and reboot: gone; (4) the Black Box saves after a VBUS cut (`[BB] saves=` counts up), and
  after a reboot the capture is listed as saved; (5) during a charger test no `[CARD] ring maintenance` or `[BB] ring
  erase` line appears between START and the end of Releasing, and the loop survey shows no erase stall in that window;
  (6) a factory wipe (0x33) erases both rings (`[RING] ... live=0` after it) and leaves 0x080E3800 and 0x080FF800
  byte-identical (`k2_flasher.py backup` before and after); (7) a unit whose kept files do not fit 111 blocks logs
  `deferred` and keeps working at 145 blocks with no cards or captures stored (host-tested only; no such unit on hand).
  Hardware 2026-11-12 (1.0.0-651-22bd3fee, integ with pdstress-ui and usb-enum): (2) twins, saved cables, settings and
  the store list identical to the dump taken before the update (`k2-flash-snapshots/2026-11-12/before-ring-639`, cards
  exported there first; the 3 old cards were dropped by the move as designed); (3) a PD charger test on an Anker IQ4
  saved `[CARD] save #1`, listed after a reboot, deleted and gone after the next reboot; (4) three captures saved after
  the run (7 ms each) and listed after a reboot; (5) no ring erase between START and the end of the run (`[BB] ring
  erase` only while idle afterwards). (1) not seen: the `[FS]` and `[RING]` boot lines were dropped from the binary log
  queue before USB came up (`[USB] drop=94`), so the move is proven only by its result. Open: with PD Stress results on
  the volume, every store at its cap leaves 2 free blocks of 111, below the 8 of `fs_migrate::kMarginBlocks`
  (`tests/test_volume_budget.cpp:210` fails; sizing decision pending).
- **PD Stress did not release Rd at its end** (open since before 2026-11-11; fixed on `k2/small-fixes`, hardware check
  pending): the run ended with the K2's Rd still on CC, the one a pd-reread presented and the run took over. Every end of a
  run (done, cancelled, a stop that skips the 5 V release, the reboot budget spent) now ends in `PdStressSession::on_finish`
  with `set_run_owner(false)` and `rd_for_run(false)`, the charger test's release path (a self-powered boot's own Rd pin
  comes back inside `rd_for_run`). Host tests: `tests/test_ui_pdstress.cpp` `test_a_*_gives_the_rd_back`.
  Validate (hardware): `k2_remote pd-reread`, start a PD Stress run, let it finish and again cancel one; afterwards CC1/CC2
  show no K2 Rd (charger-only attach: VBUS drops to 0, cc ~3.3 V) and the log has `[PD] Run start over: Rd off`.
  Hardware 2026-11-12 (1.0.0-651): NOT fixed for a run started from a pd-reread. The re-read's Rd is a sink operation
  (`[REREAD] attach taken over: Rd 1, contract 1 stay with the new owner`), not `rd_for_run`, so `on_finish`'s
  `rd_for_run(false)` is a no-op (no `Run start over` line); after done and after cancel alike the Rd stayed 30 s, at
  5 V, until `[PD] Contract released: Rd off, unused for 30 s`.
- **A refused e-marker read kept the last read's mode and acks** (2026-11-11, fixed in 472c40f9, host-tested;
  `tests/test_fusb302_scan.cpp` `test_refused_read_clears_the_last_read`). Validate (hardware): with a sink inline or
  Ra mode on, `k2_remote emarker --json` after a refused read shows `read_mode` none and 0 acks.
- ~~**Docs: `docs/CHARGER_QUIRKS.md` called the Baseus cable of the FH22 / CUKTECH notes a "plain cable"**~~ completed: reworded on `k2/small-fixes` (pattern `cable-chip-silent-alone`); the remaining "plain cable" at CHARGER_QUIRKS.md:509 is the A-to-C cable of 981c831, another cable.

- **Connection page ("Who's attached") flickers on a steady link** (2026-11-10, user report; handoff row 2c): the tab
  refreshed its info without anything new appearing. Fixed in bd9dd91b, hardware check pending.
  - Fix: rows have fixed slots -- a row-count change clears only the vacated slots and moves the closing hairline
    instead of wiping the whole body (the wipe is reserved for page entry, tab change, pop-up close). The volatile
    inputs (fast-charge verdict, D+/D-/CC ADC levels behind the usb-link family and the Rp reading, the Type-C
    row's VBUS) are debounced with a 1 s hold before they reach a row or a paint signature. Host: 0 body passes,
    0 body pixels and 0 match_live calls over 10 s per tab with a flapping fc/usb-link/ADC (tests/test_ui_conn_flicker.cpp,
    red first in b74ceb54); a 5->4->5 row-count change paints only the changed slots and ends pixel-identical to a
    forced resync.
  - Validate (host): tests/test_ui_conn_flicker.cpp. Hardware: the stream log shows 0 `[CONN] body` passes over 30 s
    on each tab with a phone inline on a live contract; replug: at most 1 full pass.
Every row below carries **Fix** (what to change, where) and **Validate** (what proves it: host tests, `make gate`,
and the hardware check). A row leaves this list when its fix is merged and the hardware check has passed; move it to
"Verified on hardware" with the date and the evidence path.

- **Connection page ("Who's attached"): a no-PD gate** (2026-11-10, handoff row 2b): tabs kept placeholder rows and
  offered Identify to a device/source that never talks PD. Fixed in bb0f93d, hardware check pending.
  - Fix: one pure "PD present" verdict per attach (`include/k2/pd/pd_verdict.hpp`, carried by `pd::Link`, Pending
    until attach+1.5 s; sink answered -> Present; Source_Caps repeated >=3 with no GoodCRC/Request -> None/offers
    unanswered; any other decoded message -> Present; else None/source never offered). With verdict None the Sink
    tab shows "No PD from this device" + why + the measured rows (Type-C, Draw), the Source tab "No PD from the
    source" + Type-C + Legacy only when the source never offered, Identify is refused with the same words (the
    alone path stays offered), and the remote state carries `kLinkNoPd`. The empty states (NO DEVICE) are
    unchanged.
  - Validate (host): `tests/test_pd_verdict.cpp` (verdict matrix + Link integration), `tests/test_ui_connection.cpp`
    (copy fits, Identify gating), `tests/test_ui_connection_page.cpp` (no-PD Sink/Source bodies in 4 rotations,
    pixel checks, greyed Identify, Present case unchanged), `tests/test_ui_no_truncation.cpp`; `make gate`.
  - Validate (hardware): Pixel -> K2 -> SSD: the Sink tab shows "No PD from this device" and "offers went
    unanswered", with the power level and the draw, and no placeholder rows. Laptop -> K2 -> SSD: the same.
    A PD charger alone, then with a phone inline: the tabs are unchanged from today, with no "No PD" message.

- ~~**An inline K2 hijacks the link**~~ completed: 026e516 (+5334c08, 122412f); plain boot passive and zero K2 TX inline on hardware (H6, P4, 2026-11-10).
- **Connection -> Source -> Refresh kills a self-powered K2** (2026-11-09, user report): fixed in 667bca2 (+ 7f73ddf,
  8cdc8c3), hardware check pending.
  - Evidence: PLUS-boot K2 powered only by the charger on the bottom port; Actions -> Refresh ran `fusb302::rescan()`,
    which opens both CC lines for 150 ms. The source dropped VBUS, the K2 died, and the next boot was a cold plain boot
    without Rd (the user had to hold PLUS again).
  - Fix, two layers (`src/core/rescan.cpp`, pure rules in `include/k2/core/rescan_bridge.hpp`):
    1. A live explicit contract (any non-inline K2, SPR mode) is refreshed with a Get_Source_Cap through the sink's one
       message gate (`pd::Sink::request_source_caps`): no CC change, no dark. Never sent while a Request or another
       message is outstanding, never in EPR mode (an unsolicited caps there is a hard reset). The answer is Requested
       like any Source_Capabilities (the source's tSenderResponse runs from its send, solicited or not, and it Hard
       Resets without a Request): an unchanged list gives the same RDO, so Accept + PS_RDY with no voltage change; a
       changed list is renegotiated. The 150 ms window covers the caps arriving only, not the PS_RDY. A source silent
       for 150 ms falls through to layer 2; a gate busy for 250 ms gives "Busy, retry" and sends and cycles nothing.
    2. The CC cycle (no contract, EPR mode, silent source). On a K2 that lives on the charger (pinned Rd, no USB host) the
       Rescan marker (`IntentKind::Rescan`, pin only, no identity) is written and read back BEFORE the lines open; a failed
       write refuses the cycle. The comeback keeps Rd from the first instruction and lands on Connection -> Source with
       "Rescanned (rebooted)". It is not a charger-test resume (`supports_run_resume`). A K2 that survives the gap
       hands the marker back (`end_reattach()`).
  - Callers: the Connection page and the remote `action` (same `Ui::run_action`) use both layers. The lab shell
    `pd rescan` (`shell_hw.cpp`) and the charger test's `pd_rescan()` still call `fusb302::rescan()` directly: both can
    still kill a self-powered K2; the charger test is covered by its run journal and Session marker.
  - Validate (host): `tests/test_rescan_bridge.cpp`, `tests/test_pd_sink_getcap.cpp`, `tests/test_rd_intent.cpp`,
    `tests/test_ui_connection_page.cpp`; `make gate`.
  - Validate (hardware, self-powered K2 on a Baseus or CUKTECH bottom port, no USB host): Connection -> Source ->
    Actions -> Refresh, twice.
    1. (a) PD source: `[RESCAN] live contract: Get_Source_Cap` then `[RESCAN] source capabilities refreshed, no CC
       change`; the caps list refreshes, no reboot, `k2_remote ping` uptime continuous, no `[PD] CC open`. The
       Black Box (`pd_trace.py dump`) shows Get_Source_Cap, Source_Capabilities, a Request with the same RDO, Accept,
       PS_RDY, and VBUS flat.
    2. (b) Fallback: a non-PD source or a source that ignores Get_Source_Cap (or Refresh in EPR mode): `[RESCAN] bridged
       cycle: Rescan marker written`, the K2 reboots once and returns on Connection -> Source with Rd and
       "Rescanned (rebooted)"; `[RDI] comeback boot: rescan pin=...` then `[RDI] comeback vouched`. Evidence into
       `runs/<date>-rescan/`.
- **A mid-run re-announce that drops one offer skips every remaining PD row** (2026-11-09, fixed in f6884c6 (re-plan in f63637d, restart rules in c6d45c9), hardware check pending).
  - Evidence: Anker 2-way splitter behind a Baseus 140 W, charger test "PD only", 3a37f22. First list: 5/9/15 V 1.5 A
    + 20 V 2.5 A. About 4 s into the run, the splitter re-split its budget with the dock on its other output and
    re-announced 5 V 1.5 A, 9 V 3 A, 15 V 3 A (20 V gone). The run: 5 V pass, 9 V pass, then 15 V AND both 20 V rows
    "skip (offers changed)". 15 V was still offered, now at 3 A instead of 1.5 A; only 20 V was withdrawn.
  - Root cause: `Runner::follow_list` (`src/chargertest/charger_test.cpp`, the block above `follow_list`) is
    all-or-nothing. It walks the pending PD rows, and the first row that `find_offer` cannot place (here a 20 V row)
    makes it `return` without following anything. The check after it in the poll loop (`offers_changed`, the
    `pdo_covers` test per row) then sets `Reason::CapsChanged`, and `skip_unit` ends every pending row of the unit,
    the still-offered 15 V row included.
  - The per-row behaviour already exists in `Runner::adopt_list`, used only after the K2's own 6 A hunt Reject
    (pattern `reject-then-reduced-list`): rows the new list still offers take the new slot and PDO word; rows it no
    longer offers are skipped as not offered; the run goes on against the new list.
  - Fix (user decision 2026-11-09: re-plan, do not give up):
    1. On a mid-run re-announce with the same wire revision, outside the excluded cases (VBUS dark, a Hard Reset's
       missing list within `kCapsReturnMs`, `preauth_tail`, EPR entry/exit with `epr_stage_ == 2` or a partial EPR
       list, the hunt-Reject path), apply `adopt_list` semantics per row instead of `follow_list`'s early return.
       Rows still offered follow the new slot and word (the 15 V row then asks 15 V at the new 3 A word); only rows
       with no offer are skipped.
    2. A row skipped this way gets a new `Reason` (suggested `Withdrawn`, card/UI text "withdrawn by source"), not
       `CapsChanged`, so the card says the source took that level away mid-run rather than "offers changed". Add the
       text to the reason table at the top of `charger_test.cpp`, the report card JSON and the Python/JS decoders
       (`tools/k2_qr.py`, `docs/site/r/card.js`) if the reason is carried in the card record; check
       `docs/QR_SHARE.md` for the reason code width before adding a value.
    3. The row in flight when the list changes: if its slot still offers it, let it finish; if not, end it as
       withdrawn and release to 5 V (the sink's single-Request gate from 3d8fa2c already serialises that release).
    4. Keep `CapsChanged` for the cases that really are a different charger: another wire revision, no list back
       after `kCapsReturnMs`, or a list where no pending PD row can be placed at all.
    5. The progress grid needs no change: it is built from the step list (98e2f39), so a re-planned list shows by
       itself. Check that `revision_` is bumped and `env_.plan_changed()` is called once per re-plan.
    6. General rebalancing (user requirement 2026-11-09: other Anker multi-port devices rebalance the same way; one more
       is tested on hardware the same evening). Every mid-run re-announce goes through the same per-row re-plan, not only
       a shrink: a list that RAISES an offer (more current, a higher voltage or an APDO coming back) re-plans too, and a
       PDO that comes back after it was withdrawn gets its rows back (pending again, not left as withdrawn) as long as the
       unit has not ended. Several re-announces in one run are normal (re-plan each time, no counter that gives up after
       N). A PPS/AVS APDO whose range or current changes keeps its row when the row's target still fits the new range;
       a target outside it is withdrawn. Note on the card how often the source rebalanced (e.g. "source rebalanced 2x")
       so a short result is explained, and log each re-plan (`[TEST] re-plan: <n> rows follow, <m> withdrawn,
       <k> back`). A rebalance never counts as a failure of the row that was running, and no Request is sent before the
       pending one finishes (the sink gate). Name the pattern `budget-reannounce-mid-run` (already in CHARGER_QUIRKS) and
       detect it by behaviour, not by vendor or VID (project rule: patterns, no VID:PID tables).
  - Tests (`tests/test_charger_test.cpp`): replay the splitter sequence (4-PDO list, rows 5 V/9 V pass, re-announce
    5 V 1.5 A / 9 V 3 A / 15 V 3 A while at 15 V or between rows) and expect 15 V run (pass at the 3 A word), both
    20 V rows `Withdrawn`, the unit not ended, and a single Request in flight throughout. Keep the existing
    `reannounce-after-cable-discovery`, `reject-then-reduced-list`, `preauth-list-after-reset` and EPR-exit tests green.
  - Docs: extend the `budget-reannounce-mid-run` row in `docs/CHARGER_QUIRKS.md` with the handling, and
    `docs/CHARGER_TEST_FLOW.md` where "offers changed" is described.
  - Hardware check: the same splitter setup, `python3 tools/ct_start.py --units pd --wait 540` (release any held PD
    contract first with `k2_remote pd release`, or START refuses with "PD hold: release it"). Expect 5/9/15 V pass and
    20 V "withdrawn by source".
  - Review of `k2/reannounce-replan` (f63637d, the rebased 1ff23a4, 2026-11-09): not merged. Gate passes; no unsafe wire behaviour in the
    branch itself. Required before merge (rebase onto `public` first):
    1. Only rows of the running unit (`unit_of(s) == unit_`) may be withdrawn or counted as placeable; today a PPS change
       during the Pd unit withdraws the PdLow rows for good (revival only looks at the running unit).
    2. Count `rebalanced`, bump `revision_` and call `plan_changed()` only when a row was withdrawn, came back or moved
       slot, never on a re-announce that changes nothing for the plan (cable discovery, Xiaomi post-auth 5 -> 6 A,
       pre-auth short list must leave the count at 0).
    3. Fix item 6 for PPS/AVS: a programmable row is still offered when the type matches, its target voltage is inside
       the new range and its current fits the new limit.
    4. **User decision 2026-11-09: a fixed offer whose current drops (15 V 3 A -> 15 V 1.5 A) keeps its row**: it runs
       at the new, lower current word and the card notes the reduced current. Only a voltage that is no longer offered
       is Withdrawn.
    5. Tests in their own commit, shown failing first; a test where a revived row actually runs and passes; `==` for the
       plan_changed count; a "between rows" case with a tick in Releasing/Baseline.
    Nits: a row whose offer only moved slot is re-queued, not Withdrawn; `rebalanced` belongs in the journal (survives a
    comeback) and the shared card; `report_card.hpp:75` says 44 values (43); commit body logdb id 409 not 401; subject
    names a pre-rebase hash; `&steps_[index_]` when `index_ == count_`.
  - Hardware runs of f63637d (the rebased 1ff23a4), 2026-11-09, splitter behind the Baseus 140 W, HID-powered K2 with
    the Rd pinned on CC2 (see `slow-rp-wake`), second device (OnePlus 15) plugged mid-run; `runs/2026-11-09-splitter/`:
    6. **A re-split during row 15 V withdrew rows that are still offered** (`A3-runlog.txt`): the list went 5/9/12/15 V
       3 A, 20 V 5 A, PPS 5 A, EPR 28 V 5 A -> 5/9/12/15 V 1.5 A, 20 V 4.1 A, EPR 28 V 4 A. The re-plan logged "0 rows
       follow, 9 withdrawn": 15 V, 20 V and EPR 28 V were Withdrawn although offered at a lower current (item 4), and the
       later EPR row ended `CapsChanged`. Expected: 15/20/28 V keep their rows at the new current; only PPS is Withdrawn.
    7. **A re-split delivered as EPR_Source_Capabilities ends the whole run** (`A6-runlog.txt`): during row 0 (5 V) the
       splitter pushed an unsolicited, complete 8-PDO EPR_Source_Capabilities with the reduced list. The runner took the
       old all-or-nothing path: row 0 Fail `CapsChanged` (5 V 1.5 A still covers the 1 A ask), rows 1..13 Skip
       `CapsChanged`, 0 pass. A complete EPR list outside the K2's own EPR entry/exit is a re-announce like any other and
       goes through the per-row re-plan; only a partial chunk or `epr_stage_ == 2` stays excluded.
    8. **`tools/k2_remote.py` cannot decode the new reason** (#42 `Withdrawn`): `ct_start.py` crashed at the summary with
       `FrameError: invalid charger-test row`. Add it to the decoder (and `card.js`/`k2_qr.py` if carried), with a test.
    9. A re-announce that changes nothing still logs "re-plan: N rows follow, 0 withdrawn, 0 back" on every run (item 2).
  - **Restart rules for a mid-run re-announce** (user decision 2026-11-09, from the runs above; they extend items 1-6 of
    the Fix and replace any all-or-nothing path left in the runner):
    1. Settle first: after any new list (Source_Capabilities, or a complete EPR_Source_Capabilities outside the K2's own
       EPR entry/exit) send no Request until the list has been unchanged for `kListSettleMs` (~1500 ms). Each list that
       arrives inside the window restarts it. The sink's single-Request gate still applies.
    2. The row in flight: if its voltage (fixed) or target (PPS/AVS range) is still offered, restart it at the new slot
       and current word; the restart is not a try (`tries` counts only source failures). Not offered: Withdrawn, then
       release to 5 V through the sink gate.
    3. Pending rows follow per row: still offered (also at a lower current, user decision above) -> keep at the new word;
       gone -> Withdrawn; offered again -> revived (pending), as long as the unit has not ended.
    4. End-of-unit sweep: before the PD unit closes, re-check the Withdrawn rows once against the current list (after a
       settle) and run the ones that came back. Withdrawn stays only for rows still not offered then.
    5. `CapsChanged` ("offers changed") only for a different charger: another wire revision, or no list back within
       `kCapsReturnMs` after a detach / Hard Reset. Never for a re-split while attached.
    6. Flapping is not a failure: no counter that gives up; keep settling and re-planning. The card and journal note
       "source rebalanced Nx" (count only re-plans that changed the plan, item 2 of the review).
    - Tests (red first, `tests/test_charger_test.cpp`): two lists 300 ms apart -> one Request, after the second settles;
      re-split during row 0 (5 V 3 A -> 1.5 A, as an EPR_Source_Capabilities) -> row 0 restarts and passes, tries=0;
      re-split during 15 V -> 15/20/28 V rows keep at the new words, PPS rows Withdrawn; list restored before the unit
      ends -> sweep runs the PPS rows; wire revision change -> `CapsChanged`.
    - Hardware: the splitter runs above (`ct_start.py --units pd`, Rd pinned on CC2 until `slow-rp-wake` lands), second
      device plugged at "Running" and unplugged later: no row ends `CapsChanged`, the card shows "rebalanced".
    Done in c6d45c9, hardware check pending: items 6-9 and the restart rules 1-6 in `src/chargertest/charger_test.cpp`
    (settle window kListSettleMs with window restart, in-flight row restarted at the new slot/word without counting a
    try, complete EPR_Source_Capabilities re-splits through the per-row re-plan with EPR rows placed on positions 8+,
    end-of-unit sweep in next(), CapsChanged only for another wire revision or no list back within kCapsReturnMs, no
    give-up counter, no-op re-announces not counted or logged); item 8's decoder entry ("withdrawn by source", #42)
    was already carried by f63637d in k2_remote.py / k2proto.js / qr_corpus.py / report_card.py / card.js, now locked
    by a test. Tests red first in 07e8965 (21 failing checks), green after.
    Not a K2 bug, for the quirks doc: on this splitter every PPS Request is Accepted, VBUS then falls 5 V -> 2 V instead
    of rising, PS_RDY is sent anyway and the Rp drops ~500 ms later (`pps-accept-then-collapse`, `A2-runlog.txt`; the
    card's "source lost" fail is correct). EPR 28 V passes through the splitter when its budget allows.
    Done in f6884c6 (+ b193e56): items 1-5 implemented in `src/chargertest/charger_test.cpp` (running-unit scoping,
    plan_moved-only counting, two-tier voltage-based find_offer, fixed current drop keeps its row), all nits
    (slot-move re-queue, rebalanced in the journal header byte 9 and card format v8, the 43-values comment, the
    logdb id 418 / post-rebase hashes in the branch commits, the guarded `&steps_[index_]`); tests red first in
    ff42512.
- **A source holding the wrong voltage on the 5 V contract fails the unit as "no reattach"** (2026-11-09, fixed in 77b8fe8,
  hardware check pending, found
  in the hardware run of a1da8c3; `runs/2026-11-09-splitter/streamB2/`, `ct-B2` output in the session log). Anker
  2-way splitter behind the Baseus 140 W, OnePlus 15 plugged into its other output during the unit detach (PPS, ~8.7 V).
  - Evidence: the unit attach got the re-split list 5/9/12/15 V 1.5 A + 20 V 2.5 A (the re-plan skipped PPS/EPR rows as
    NoOffer, correct), Requested PDO 1, Accept + PS_RDY, but VBUS read 7.55-7.60 V the whole time (149.57 s on). The
    attach waits for `safe5(vbus)` (`poll_attach`, `src/chargertest/charger_test.cpp` ~:1576), so it never settled;
    at 151.73 s the splitter cut VBUS and Rp (the K2 detached at 152.24 s, "no Rp"), and at 152.73 s
    `kAttachContractMs` (3000 ms from the caps) ran out: `fail_unit` failed all six PD rows `NoReattach`, tries=0,
    "measured 1633 mV" (a VBUS reading mid-decay). The card says "no PD after re-attach at 1.63 V", which is false: PD
    came back, the voltage was wrong.
  - Fix: tell the cases apart in `poll_attach` when the wait fails. A contract at PDO 1 whose PS_RDY was seen at any poll
    of the wait (latched, `contract_wrong_`) with VBUS outside vSafe5V is a new reason (e.g. `WrongVoltage`, "5 V contract
    held at 7.6 V") that records the highest
    VBUS seen during the wait, not the reading at the timeout; no caps at all stays `NoReattach`. Also a source-side
    drop (Rp gone) during the attach wait restarts the wait once (the splitter came back with its standby pull-up,
    `slow-rp-wake`, ~1.1-1.7 s after a steady Rd) instead of letting the timer run on. Decoder entries in
    `k2_remote.py`, `k2proto.js`, `qr_corpus.py`, `report_card.py`, `card.js` (same pattern as #42 Withdrawn).
  - Not a K2 bug, for `docs/CHARGER_QUIRKS.md`: pattern `shared-bus-split`: on this splitter, with a PPS sink on the
    other output, the K2's port carries that output's voltage (7.6 V) under a 5 V contract. The other device's PPS
    voltage sets both ports; the 5 V contract is not honoured.
  - Validate: host tests (red first) in `tests/test_charger_test.cpp`: PS_RDY at PDO 1 + VBUS 7600 mV for
    kAttachContractMs -> WrongVoltage with measured 7600; no caps -> NoReattach as before; Rp lost at 1.5 s then caps
    again at 3.2 s -> the unit runs. Hardware: the same setup, OnePlus on PPS before START: the card names the wrong
    voltage; OnePlus unplugged: the unit runs.
  - Hardware on be3f589 (2026-11-10, `runs/2026-11-09-splitter/`): (B3) OnePlus on PPS before START: START's own
    preflight refuses with "VBUS not safe 5V" on screen (VBUS 7.7 V under the PDO 1 contract), so the new attach-wait
    path is not reachable that way; the refusal reason was on screen only (no `[TEST]` log line, `ct_start.py` printed
    just "run id still 0"). Fixed in f074898, hardware check pending: the refusal is now one
    `[TEST] preflight refused: <reason> (<VBUS> mV)` log line (src/chargertest, logdb id 419) and `ct_start.py`
    prints it when the run id stays 0. (B4) OnePlus
    plugged around the unit detach: the attach got the split list at a clean 5 V, 5 pass / 4 skip (EPR, SPR AVS, PPS,
    EPR AVS not offered), card correct. WrongVoltage itself stays covered by the streamB2 replay test only; the splitter
    did not repeat the 7.6 V attach.
  - (B5, 05b1703, 2026-11-10, `runs/2026-11-10-splitter-wrongv/`) Same as B3: OnePlus charging on the other output,
    START woke the port, PS_RDY at PDO 1 with VBUS 8.47 V, START went back to Review with no log line ("START did not
    start a run"); the Baseus then cut the splitter (its load balancing), the second START refused "VBUS dropped to
    1.05 V after the PD rescan". The inline latch also fired once at VBUS 0.97 V with no current and no far Request
    while the port was dead (cleared later). So the live WrongVoltage path is unreachable from START: the preflight
    owns this case. Fix (folds into the preflight-reason item): the preflight refusal says "VBUS 8.5 V on a 5 V
    contract (shared bus)" in the log, on screen, and in `ct_start.py`, and the card records WrongVoltage with the
    measured value when a START is refused for it.
  - Verified on 05b1703 (2026-11-10, CUKTECH C3 -> splitter, `runs/2026-11-10-splitter-cuk/`): a re-split **while a
    row runs** (OnePlus plugged after row 0): re-announce with 4 PDOs (PPS gone, 15 V 1 A), 7 PPS rows Withdrawn, a
    Request 1.9 ms after the new caps, row 3 ran 15 V at 1000 mA and passed; no unrequested level. `slow-rp-wake`
    Rd-seek: a plain `pd-reread` on the sleeping port (CC2 2995 mV) held Rd on CC2 alone and got caps after 1648 ms.
    No shared-bus voltage on the CUKTECH (9.10/12.13/15.07 V with the phone charging), and PPS at no load passed
    through the splitter there and on the Baseus direct (run 4/5): `shared-bus-split` and the PPS collapse need the
    Baseus 140 W top port behind the splitter. The Baseus balances by cutting power to its ports 2-3 times.
- **PPS collapses on the splitter at no load (`pps-off-at-no-load`, suspected)** (2026-11-10, step 1 fixed in e38c42c
  (`pd request --over-load`, lab-only, passive-far-sink gate), k2-review fixes in 2a010ae (far-sink control messages
  count as a far PD message, /api/frame strips the over-load flag, the far-sink CC reading cleared on attach/detach),
  hardware check pending; `runs/2026-11-10-splitter-pps/`,
  `runs/2026-11-10-op15-sniff/`). Anker 2-way splitter behind the Baseus 140 W,
  list 5/9/12/15 V 3 A, 20 V 5 A, PPS 3.3-11 V 5 A, EPR 28 V 5 A.
  - Evidence: the charger test (run 9, be3f589) passes every fixed row and EPR 28 V, and fails all five PPS rows "source
    lost" (~1.8 V). On the wire: Request PDO 6 PPS -> Accept -> VBUS starts falling ~46 ms later, ~2 V within ~250 ms
    at 0 mA, no PS_RDY, port restarts ~2.3 s later (`bb.txt`). A OnePlus 15 on the same port (sniffed inline) charges
    on PPS: 5.5 V 2 A, 7.5, 8.0, 8.2 V, then +40 mV steps up to 9.24 V 3.5 A, every step Accept + PS_RDY.
  - Ruled out on hardware with manual `pd request 6 --mv ... --ma ... --confirm` (all collapse the same way): PPS at
    5.0 V 1 A (no voltage change), 7.2 V 3 A, 5.5 V 2 A (the OnePlus's exact first request); 5.5 V 2 A from a
    throwaway build with bit 22 (EPR Mode Capable) cleared, so the RDO matched the OnePlus's bit for bit
    (`bb-noepr.txt`); after a Discover_Identity ACK (Anker 0x291A, as the phone got); from a 5 V 3 A contract
    (`identity-first.txt`, `pdo1-3a.txt`). Left: the phone draws current, the K2 draws 0 mA.
  - Not testable today: every load on the K2's top port is a sink the inline guard sees (a 5-15 V PD device sends
    Get_Source_Cap; an Xbox controller and a 390 mA USB light show sink-level CC), so `pd request` refuses "inline: a
    live sink is attached" - correct behaviour. The PA8 lab load pulses only up to 200 ms and its guard refuses once
    VBUS sags (`reason=vbus_low` at 3.38 V ~100 ms after the request).
  - Step 1 (diagnosis, implemented in e38c42c, host-tested, hardware check pending): a lab-only
    `k2_remote.py pd request N ... --over-load` that lets the K2 request while a far
    sink is attached, only when that sink has sent no PD message this attach (a passive load: Rd only, no Request,
    no Get_Source_Cap); refused otherwise and never reachable from the UI or the charger test. The gate derives
    from the existing foreign-evidence tracking (`pd::over_load_allowed` over `fusb302::over_load_facts()`: inline
    latch / sink Rd on CC / foreign Request vs. a Request we did not send and the sink-role records the engine
    filed). Hardware: splitter ->
    K2 -> the USB light (Rd on both CC, ~390 mA at 5 V), `pd-reread --pin 2 --no-run`, then
    `pd request 6 --mv 5500 --ma 2000 --confirm --over-load`: holds -> no-load is the trigger; collapses -> look at
    what else the phone does (its Request timing is ~1.5 s after PS_RDY, the K2's is longer).
  - Step 2 (done ahead of step 1 on a user decision, 2026-11-10, 96a798d; hardware check pending): the charger test
    records a PPS row with the signature "Accept, VBUS falls at ~0 mA, no PS_RDY" as a skip "needs load" (`Reason::NeedsLoad`,
    #44, pattern `pps-off-at-no-load`), not a fail; catalogue entry in `docs/CHARGER_QUIRKS.md` (behaviour, no VID:PID).
    Rule: programmable row, Accepted, no PS_RDY, VBUS under 85 % of the level, current under 50 mA; fixed rows, a seen
    PS_RDY, current drawn, Hard Reset and Reject keep their reasons; no chain skip. Host-tested. Still open: the
    cause is unproven until step 1 (a load decides), and the same signature on another source would read "needs load"
    too, so step 1 may narrow the rule.
  - Validate: host tests (red first) for the `--over-load` gate (refused after any far PD message, refused with no
    far sink) and the signature rule; the hardware step above.
- ~~**The splitter's sleeping port still needs the Rd pin outside a charger-test START**~~ completed: opt-in Settings > Wake sleeping port (f0d79fb, c3f46d1), woke the sleeping splitter port on hardware 14f9d24 (IQ4 -> splitter, Rp answered 3.86 s after the Rd, 6 PDOs). Still open: the boot scan can latch the CC2 bias net first (wake ~3 s late); START's VBUS wait vs the 1.1-1.7 s wake and the "Source asleep" idle hint are batch 3 (k2/start-wake-wait) - fixed in 53da186, hardware check pending: ct_start.py's preflight waits VBUS_WAIT_S (5 s) for a dark port's VBUS before START presents Rd and names a standby-signature open line ("source looks asleep") when it gives up; the idle Source tab / bar say "Source asleep: START or Refresh wakes it" when an open line reads 2.8-3.15 V with VBUS dark and Wake sleeping port off. Host-tested (tests/test_ct_start.py, tests/test_ui_connection.cpp, tests/test_rdseek.cpp), red first in 8dba9c8.
- ~~**A leftover Rd pin makes an inline K2 Request at attach**~~ completed: b60c702 + ce6bbdb + df8e004; Home "Rd pin CC2" badge and `pd status` pin verified on c700284.
- ~~**`k2_remote.py cards` cannot read format v8 cards**~~ completed: 26f297f; `cards list` / `cards export` read the v9 cards on hardware 2026-11-10.
- **An inline latch leaves the far sink on Type-C current: hand the contract back with a Hard Reset** (2026-11-10,
  connection matrix P4, 05b1703, `runs/2026-11-10-connection/P4/`): PLUS-boot K2 on a Baseus 140 W, self-hold PDO 1
  Ready at 1291 ms; OnePlus 15 plugged on the bottom port at ~19.0 s; the inline latch fired ~300 ms after IBUS passed
  50 mA and dropped Rd in the same write (`SWITCHES0 <= 0x08`, `LINK inline=yes`), then no TX for 40 s. Correct, but
  the Baseus keeps its contract with the K2 and never re-sends Source_Capabilities, so the phone sat at 5 V ~2 A with no
  PD contract of its own. Pulling the top plug for ~1 s (the stand-in for a Hard Reset, `runs/2026-11-10-connection/
  P4-handback/`) proved the recovery: the K2 came back on a plain boot with `pin=0,0,0,0`, no marker (the follower had
  removed `/rd.rec` on the inline latch), no K2 TX, and the phone negotiated PPS itself (Requests every ~500 ms, 8.97 V
  3.37 A, 30 W).
  - Fix: when the inline latch fires while the K2 owns an explicit contract (self-hold, a request, a charger-test row),
    (1) wait until the comeback record is removed from the volume, (2) drop Rd, (3) send one Hard Reset (TX needs no
    Rd). A self-powered K2 dies in the VBUS gap and returns as a passive plain boot; a host-powered K2 rides through and
    stays passive. Never if the K2 holds no contract (nothing to hand back) or the far end already has its own (a far
    Request seen). One hand-back per attach. Order is the whole point: a reset before the record is gone brings the K2
    back with Rd from the first write and it fights the phone (X1 in `docs/CONNECTION_MATRIX.md`).
  - Caveat (2026-11-10, the Identify capture below): after a Hard Reset the OnePlus 15 came back on **PDO 1, 5 V**
    and stayed there for minutes, twice; the P4 stand-in was a full unplug (VBUS and CC gone), after which it chose
    PPS 9 V. So a Hard Reset hand-back may leave the phone at 5 V, which is no better than today. Step 0 before any
    code: with the lab reset, hand back once and watch the phone for 60 s; if it stays at 5 V, the hand-back needs a
    real detach (only the user can do that: show "replug the phone for fast charge" instead of resetting).
  - Lab: `k2_remote.py pd reset --inline --confirm` sends the same Hard Reset while inline (today `pd reset` refuses
    "inline: a live sink is attached" with no override), for the hardware check and for diagnosing the far sink's
    renegotiation. Same lab gating as `--over-load`: refused during a charger test, logged as a lab op.
    Lab part done in 988bc65 (`pd reset --inline --confirm`, flag byte on CMD_PD_RESET, `pd::lab_reset_verdict` gate:
    refused while a charger test runs, both flags required, logged `[RMT] pd hard reset lab inline flags=0x%02X`,
    logdb 420; host-tested `tests/test_pd_passive.cpp`, `tests/test_remote_proto.cpp`, `tests/test_k2_remote.py`),
    Hardware check done 2026-11-10 after e12dcee (the driver had dropped it): Pixel inline on the Anker IQ4, VBUS 9.09 ->
    5.37 V for ~1.5 s, then the Pixel re-requested 9 V by itself. Step 0 answer: phone-dependent (Pixel recovers,
    OnePlus 15 stayed at 5 V). Operator decision 2026-11-10: build the hand-back anyway, in two phases.
  - Phase 1, lab only (batch 3): `k2_remote.py pd handback --confirm` runs the whole Fix sequence above - record
    removed (wait for it), Rd dropped, one Hard Reset - only when the decision allows it (contract owned + inline, no far
    Request seen, first hand-back this attach); otherwise it refuses with the reason. Logs each step and, 60 s later,
    one `[LINK] handback result` line: the far sink's highest Request voltage seen (or "no Request: Type-C current").
    `pd reset --inline --confirm` stays the raw single reset. Fixed in c347bb3, hardware check pending: Cmd::PdHandback
    0x49 with the pure decision `pd::handback_verdict` (verdict on the wire and in the log, logdb 460-466), the ordered
    sequence in k2/core/handback (record gone before the reset is queued, 10 s record-wait timeout aborts without a
    reset, one reset via `fusb302::sink_hard_reset(lab_inline=true)`, one result line 60 s later); host-tested
    (truth table, step order, dispatch, driver-level reset-on-the-chip, CLI). Step 0 hardware check (hand back once,
    watch the phone 60 s) still owed to the k2-hw pass.
  - Phase 2, tester UI (after phase 1 is verified on hardware): when the decision fires on its own, a notice "Hand
    control back to the charger?" with a countdown; OK = hand back now, Back = keep as is (the far sink stays on Type-C
    current, the notice offers "Replug the phone for fast charge"). Timeout = hand back (operator decision
    2026-11-10: the devices get control back unless the user presses Back; the reset cuts the far sink's power for
    ~1.5 s, so the countdown is visible on screen). One notice per attach; never during a charger-test run.
  - Validate: host tests (red first) on the decision: contract owned + inline -> record removed before the reset is
    queued; no contract / far Request seen / second latch -> no reset. Hardware: repeat P4 HID-less, the black box of the
    comeback shows the phone's own Request above 5 V and no K2 TX; repeat with HID, the K2 stays up and passive.
- **Home footer shows "PD 0V5.82A" for a sniffed PPS contract when the K2 missed the caps** (2026-11-10,
  `runs/2026-11-10-connection/P4-handback/home.png`, 05b1703): fixed in 27255b3 (red tests in 39ca0e4), hardware check
  pending. The K2 booted ~1 s after VBUS returned, so the Baseus's
  Source_Capabilities came before the trace started (`num_pdos: 0`); the phone's Requests (PPS, every ~500 ms) were
  decoded with no PDO list, as a fixed RDO: no voltage (0 V) and the PPS bits read as max current (5.82 A, also on the
  IBUS "max" label). `src/ui/home_proto.cpp` `derive_proto` takes the `ctr.valid && pd_link` branch into `from_pd`.
  Seen again in H6 (Anker IQ4 100 W -> K2 -> OnePlus 15, plain HID boot, `runs/2026-11-10-connection/H6/`): "PD
  0V5.62A" at 9.09 V 2.45 A, and here the black box **did** sniff the Source_Capabilities (89508 ms) while
  `state` still says `num_pdos: 0`. So missing the caps at boot is not the whole cause: sniffed caps on an inline
  link are not stored where the decoder looks. Fix both: store the sniffed caps while inline, and never decode a
  Request without them.
  - Fix: a contract decoded without its Source_Capabilities has an unknown PDO type: show the measured level and no
    current ("PD 9V", tag only), never a value decoded from a guessed RDO layout. A Request repeated every <=10 s with
    no caps is the PPS keep-alive pattern: label it "PPS 9V" from the measured VBUS. `fc: PD MTK` in `state` for the
    same link is likely the same misread; check.
  - Validate: host test on `derive_proto` with a contract and no caps -> no current, measured voltage; with a periodic
    Request -> PPS tag. Hardware: repeat the P4-handback replug, footer reads "PPS 9V" or "PD 9V".
  - Hardware be71f10 (Anker IQ4 -> K2 -> Pixel, fixed 9 V, K2 rebooted mid-contract, `runs/2026-11-10-merge2-hw/
    pps-footer*.png`, `pps-sniff`): footer "CC 9V", no current, no "max" label - correct. `fc: PD MTK` fixed in
    138eebf: a settled fixed contract is silent (no PD frame in 14 s), so no Request is ever decoded and pd_active()
    stays false; the D+/D- classifier now applies the rule below - CC attached, VBUS above vSafe5V (> 5.5 V) and
    no D+/D- handshake seen this attach = "PD (not decoded)", never a legacy mode (host tests in
    tests/test_fastcharge_classify.cpp; the passive CC2 bias-net level ~1.69 V is deliberately not an input).
    Hardware check pending. The own-contract footer rule (row's last bullet) is fixed in 9106849 (red tests in
    94164a6), hardware check pending: when the K2's own sink holds the contract (SinkStatus ready/held, pos and
    PDO known), derive_proto uses that contract - AVS pos -> "AVS 12.6V", PPS -> "PPS 9V", fixed -> "PD 9V 3A"; the
    sniffed contract only for a far sink. The "PPS 9V" label is still
    unverified on hardware: needs a PPS sink (OnePlus 15 on the CUKTECH; it takes only PDO1 5 V on the Anker IQ4,
    with or without the K2).
- ~~**Sink Identify inline drops the phone from 9 V to 5 V**~~ completed: 6df54fa; inline Identify refused with and without --confirm, VBUS held 9.076 V, Sink tab "sniff 18D1:4EE1" (Pixel, be71f10). Fix item (2), active Identify of a phone alone on the K2, fixed in 7124847, hardware check pending:
  - Decided from the link state, not a confirm (`pd::identify_alone`, k2/pd/pd_link.hpp): alone = not inline, VBUS dark (known reading), no source caps this attach, and the link's waiting verdict is DualRolePort (an Rp toggling ~every 100 ms - the phone). A steady-Rp charger alone is ChargerWaiting there, so Identify stays NoDevice/refused as before; inline stays refused (batch 2, unchanged).
  - CC sequence chosen: plain boot with the phone alone the K2 is passive (no Rd, no Rp); Identify is offered on the Sink tab -> the driver presents Rd on both CC lines while no CC is known (then the active line), never Rp, so the K2 cannot become the phone's power source -> the phone settles as a source and drives 5 V, its Source_Capabilities arrive and the attach completes -> the Identify sequencer runs as its sink partner (Discover Identity, SVIDs, Modes, Sink caps, Status, Revision) with Auto-CRC on and Rd held on the active line -> when it ends the presented Rd is released (the phone sees a detach and stops sourcing; VBUS dark again).
  - Validate (host, done): test_pd_link predicate matrix (alone/inline/VBUS-up/caps/ChargerWaiting/Unknown), test_fusb302_scan alone-starts-and-presents-Rd-only, charger-alone refused as today, inline refused; test_ui_connection_page offers Identify when alone. Hardware: phone alone on the bottom port (HID-powered K2), Sink tab -> Identify shows the phone's VID/PID; the black box shows Rd presented (SWITCHES0 PDWN, never an Rp of ours), the Discover Identity answered, Rd released afterwards, VBUS at 5 V only while Identify runs; a charger alone still NoDevice/refused.
  - Also wrong when the K2 itself is the sink (2026-11-10, d6c90e7, UGREEN Nexode Air 65 W, `pd request 7` = SPR AVS
    9-20 V during the AVS sweep, `runs/2026-11-10-merge2-hw/avs-footer.png`): the footer reads "PD 13V" (earlier
    "PD 10-11V") for an AVS contract at 12.6 V. The footer takes the sniffed contract (fusb302::contract(), Requests
    heard on the wire); the K2 never hears its own TX, so it falls back to the capless "PD <measured>" text. Fix: when
    the K2's own sink holds the contract (SinkStatus ready/held, pos and PDO known), derive_proto uses that contract:
    AVS pos -> "AVS 12.6V", PPS -> "PPS 9V", fixed -> "PD 9V 3A"; the sniffed contract only for a far sink. Host test on
    derive_proto with an own AVS / PPS / fixed contract.
  - Row A rework (handoff 2026-11-10d, runs/2026-11-10-idalone-op15): fixed in 18be8bc, hardware check pending. The dual-role
    toggle classifier moved into the link layer (DrpTrace in ra_guard.hpp: >= 2 rising and >= 2 falling edges in 2.5 s,
    high >= 1200 mV / low <= 400 mV; a steady CC2 ~1.69 V bias or a steady Rp never reads DualRolePort); an alone-Identify
    presents Rd and waits for a Ready contract of this attach settled >= 200 ms (plain-stamp ready_at, no ready_at|1 wrap)
    with a bounded 4 s timeout before the first VDM; the line is handed back on every exit; the result stays on the Sink
    tab / identify-device until NoSource or ChargerWaiting for >= 2 s. Host: test_pd_link DrpTrace cases,
    test_fusb302_scan wait/timeout/release/stale-CC cases (red in 59af715, green in 18be8bc).
- **Charger test: "Cable OFF" says nothing about what it does** (2026-11-10, operator report): fixed in 2030c3b, hardware check pending. The wizard's step 2
  read "Cable" with the value "OFF", which said nothing about what it does (the e-marker identity the K2 presents to the
  charger, the same list as Tools -> Spoof). Wording only, nothing else in the flow changed (the Cable step still shows
  every time, remembered pick or not):
  - Step 2 title "Spoof cable"; its first row "Off (real cable)"; the built-ins and clones keep their names and ratings.
    Review row `Spoof  Off` / `Spoof  EPR 50V 5A`.
  - The guard's Refuse stage ("Cable on plug": a real cable between the charger and the K2) says why: "Cable connected:
    the spoof won't reach the charger." Two options: `Start anyway` and `Start, skip spoof` (this run without the
    identity; the remembered pick stays). `Cancel` goes: Back already returns to Review.
  - Docs (USER_GUIDE, CHARGER_TEST_FLOW "Wizard steps" and the Refuse stage, UI_DESIGN), `ct_start.py --cable` help and
    the remote/web stage names use the same words.
  - Validate: host tests on the step title, the first row, the Review row, the Refuse text and its two options, and
    that "Start, skip spoof" leaves the stored pick unchanged; hardware screenshots of step 2, Review and Refuse.
- **Inline Identify refusal answers "busy"** (2026-11-10, be71f10, CUKTECH C1 -> K2 -> Pixel inline): fixed in 29aae2f
  (red tests in 76d6a25), hardware check pending. Since 6df54fa an
  inline K2 refuses Identify (correct, no TX, VBUS held 9.076 V), but `k2_remote.py identify-device [--confirm]` prints
  "command 64 failed: busy": `Ui::IdResult::Refused` maps to `remote::Status::Busy` (src/core/remote.cpp
  identify_device). Give the inline refusal its own result (`IdResult::Inline` -> the pd::Err::Inline status the other
  inline refusals use) so the tool says "refused: inline - the Sink tab shows the sniffed identity"; a running charger
  test stays "busy". Host tests on the mapping and the k2_remote text.
- **A `pd-reread` leaves the contract held: START refuses "tool busy"** (2026-11-10, b14c1b9, UGREEN Nexode Air 65 W
  on the top plug, `runs/2026-11-10-merge2-hw/ugreen-pd.txt`; fixed in 3b3fb2c, hardware check pending): after a plain
  `k2_remote.py pd-reread` (reread done,
  7 PDOs) `pd status` reads `held=True pdo=1 5 V`, and `ct_start.py` START is refused "[TEST] preflight refused: tool
  busy (5100 mV)" - twice, also after `pd-reread --abort` (the run had already ended, so abort had nothing to release).
  Only `pd release` cleared `held`. Fix: a re-read that ends leaves no held contract behind (or START treats a re-read's
  own leftover PDO 1 hold as its to take over, like the self-hold); the refusal says which tool holds it ("re-read
  holds 5 V: pd release"). Host test: re-read done -> START allowed.
  Done in 3b3fb2c: a finished re-read's own leftover PDO 1 5 V hold (its linger, `pd::reread_own_hold`) is taken over
  like the self-hold - `Ui::busy_reason()` lets START through and the Ra arming treats it as self_hold, so both the
  preflight and `ct_start.py --cable ...` proceed; a user trigger's hold still blocks. Every START refusal now prints
  its reason: the busy preflight line names the holding tool, the cable-arm refusal is logged, and ct_start.py prints
  any `[TEST] ... refused` log line with the run id.
  Again on 72c2e28 (CUKTECH C1, top plug): after `pd-reread` + `pd release` (`pd status`: ready, held=False, pdo=1)
  `ct_start.py --cable builtin:cuktech-6a` ended "START did not start a run" with NO reason printed; a K2 reboot cleared
  it and the run passed 21 / 0 / 3. So a re-read's leftover contract blocks START even when `held` reads False, and the
  refusal can be silent - every START refusal must print its reason (B3 rule).
  Done in 3b3fb2c: the leftover Ready contract no longer refuses the Ra arming (emkra self_hold), and the arm refusal
  is logged ("[TEST] cable arm refused: %s") and printed by ct_start.py.
- **After that release the whole PD run failed "no PD after re-attach" at 5.10 V** (2026-11-10, same rig, right after
  re-read -> abort -> `pd release` -> `pd-reread --pin 0 --no-run`): 0 pass / 25 fail, VBUS 5.10 V the whole run, every
  row "no PD after re-attach" - the source never saw the K2's planned re-attach (VBUS never dropped). Not yet known
  whether the lab sequence left the K2 in a bad state or the charger does not re-announce: a clean replug run decides
  it (next step). The step-walk rows read "unknown (160)": the walk's Pending detail (kDetailStepWalk) printed as a
  sink result by k2_remote when the row never ran - print it as "not run".
- **The PPS step walk fails a good source: its base level is read before the output settles** (2026-11-10, aebb430,
  UGREEN Nexode Air 65 W, `runs/2026-11-10-merge2-hw/ugreen-pd3.txt`, `ugreen-walk.tsv`, fixed in 9cbd472, hardware
  check pending): the charger test's walk on
  PPS 5-21 V failed "steps ignored" (22 pass / 1 fail). A manual walk with 2 s per step shows the source follows
  every +20 mV step on both APDOs (+17..+21 mV), except the first step after the jump to the 13.0 V base: base read
  13007 mV (still settling down), first step 13009 mV (+2). The walk takes the base sample as soon as the base level
  is granted; a source that overshoots and settles makes the first move read ~0 or negative. Fix: the walk's base (and
  each step) waits until VBUS is steady (e.g. 3 samples within 3 mV, bounded by a timeout) before it records the level;
  the sum rule stays. Host test with this shape (base 13007 settling to 12990, then +20 mV steps) must pass. Done:
  walk_step records a granted level only once VBUS is steady (WalkSteady: 3 samples within 3 mV inside a 300 ms
  window, bounded by a 2 s timeout per level), sum rule unchanged; host test with the row's shape passes.
  **Second shape: the base is a flat overshoot PLATEAU** (2026-11-15 UGREEN QA, k2/qa-fixes, hardware check pending): the
  same row 41 passed in run 1a and failed "steps ignored" (detail 0) in run 1b. The base request overshoots to 13091 mV and
  holds it flat ~540 ms, then drops to ~13010 mV and creeps up; the walk's earliest base read (~640 ms after the Request:
  500 ms stable hold + the steady window) lands inside the plateau, so the base is 80 mV high and the five +20 mV steps add
  up to ~0 (the later levels dwelled 2.54 s, 2.54 s, 0.98 s, 0.58 s, 0.58 s: the steady window exits early whenever the
  output is flat, that is by design). No dwell fits every plateau (row 35's held the same level over 1.1 s), so
  `Runner::walk_step` re-bases once on the signature: the first step's level a full quantum below the base
  makes that level the base (`walk_rebased_`, one extra step). Host tests: plateaus of 300, 540, 900 and 1400 ms pass,
  a source that ignores the steps still fails "steps ignored".
- ~~**Wake sleeping port ON breaks the charger test's unit re-attach**~~ completed: 1b0c62f (run-owner flag in the wake gate, Wake OFF releases the wake's Rd); UGREEN with Wake ON 23 pass / 0 fail and Wake OFF dropped VBUS to 0 on hardware 72c2e28. Open: the boot scan can still latch a dark CC2 first (released after 3 s).
- **Crossed CC through the K2: tell the user to flip a cable** (2026-11-10, fixed in 7d1ae17, hardware check pending, connection matrix H22, be71f10, `runs/2026-11-10-merge2-hw/`
  dead-chain, attach-noreact.png): Anker IQ4 -> C-C cable -> K2 -> C-C cable -> Pixel, VBUS never came up, the K2 sat at
  "No charger". The K2 passes CC1->CC1 and CC2->CC2, and each cable's orientation picks which pin its CC wire lands on,
  so the charger's CC and the phone's CC can end up on different pins and never meet. Evidence: Anker alone = steady
  3.30 V Rp on CC2; Anker + Pixel = CC2 steady 500 mV (the Anker's Rp loaded only by the Pixel cable's e-marker Ra,
  not a sink, so the Anker never enables VBUS) while CC1 cycled 0 / 1.2 / 1.8 / 3.3 V (the Pixel toggling alone).
  Flipping the Pixel's cable at the K2 fixed it at once; it had worked three times before by orientation luck.
  NOT REPRODUCED (2026-11-10 afternoon, 72c2e28): IQ4 direct on the K2 plug + Pixel on its cable in the K2 receptacle,
  IQ4 -> cable -> K2 -> Pixel direct, and IQ4 -> Anker splitter -> K2 plug + Pixel on its cable (19.7 V): every
  cable orientation charges (~9.4 V / 19.7 V) (the Pixel attaches on CC1 or CC2;
  the other line reads its cable's Ra, 0.5-0.6 V), the detector stays silent (correct). So the "CC lands on the other
  pin" explanation is unproven: the morning failure may need another cable, the IQ4's other port or another port
  state. Re-test with the morning's exact cable and port before trusting the cause; the detector is harmless meanwhile.
  - Detect, passively (no Rd, no Rp, no TX), with VBUS dark (< vSafe0V) for >= 1 s, from the per-tick ADC levels the
    waiting classifier already samples (raguard::RpTrace, pd::Link):
    1. Rp-vs-Ra on one line (Rp loaded only by a cable's Ra: steady 0.2-0.8 V, below the sink band) AND a dual-role
       toggle (RpTrace DualRolePort) on the other line = crossed (the case above).
    2. Steady charger Rp on one line AND a dual-role toggle on the other line = crossed (non-e-marked cable).
    3. Rp-vs-Ra on one line and nothing on the other = a cable with no device or a plain sink on the other pin:
       a plain sink's Rd is invisible without a pull-up, so this one says "no device seen; if one is plugged in,
       flip a cable" (a hint, not a verdict).
    Never when inline, a contract exists, the K2 holds Rd/Ra, or Wake sleeping port holds its line.
  - Show: Source tab / bottom bar "CC CROSSED - flip one cable" (case 1/2), "Flip a cable?" hint (case 3); Home
    footer the same; `state` gets a link flag (kLinkCrossed) and k2_remote prints it. Log one [LINK] line per edge.
  - Optional later, lab-gated: confirm case 3 with a < 5 ms FUSB302 pull-up measure on the silent pin (below
    tCCDebounce, so no sink attaches); only if the passive cases prove too weak on hardware.
  - Validation: host tests with recorded traces (this rig's levels; a non-e-marked cable; a charger alone must NOT
    read crossed; a DRP phone alone must NOT read crossed); hardware: Anker -> K2 -> Pixel both orientations of each
    cable (4 combos), the crossed ones show the message within 2 s, the working ones never do.
  - Implemented (7d1ae17): `raguard::CrossTrace` (`include/k2/pd/cc_crossed.hpp`), per-line statistics over 1.6 s,
    VBUS < 1 V for >= 1 s, steady Rp threshold 2.4 V; gated off while a line is held (`LinkInput.line_held`: Wake
    sleeping port or a boot pin). Home Idle row reads "CROSSED: flip one" (17-char field). Open: a DRP phone alone
    through an e-marked cable must not read crossed (needs a charger's pull-up for the 0.2-0.8 V line) - check it.
- ~~**A dual-role phone alone reads as "CHARGER WAITING"**~~ completed: 9189def; Source tab + bar read "Dual-role port" (Pixel alone) and "Charger waiting" (CUKTECH, splitter) on hardware 2026-11-10.
- **The sink re-requests a held contract by position on a re-announce** (2026-11-09, fixed in 1d45a76, hardware check
  pending). `src/pd/pd_sink.cpp` (Source_Capabilities while held, ~:717-725) re-requested `want_.pos`, and
  `plan_request` (~:128-139) ignores the held voltage for a fixed PDO. A source that re-announces 5/9/20 V while the
  K2 holds 15 V at PDO 3 makes the sink ask 20 V by itself: a legal Request (advertised) but a voltage nobody chose,
  with the cable limit unchecked. Also a Source_Capabilities that arrives in `Transition` while held, with no release
  pending, gets no Request (the source then Hard Resets after tSenderResponse).
  - Fix: on a re-announce while held, look the held level up by voltage (fixed) or range (programmable), not position:
    found -> Request it at its new slot and current word; not found -> Request PDO 1 (5 V) and report the hold lost to
    the owner (charger test: Withdrawn per the re-plan row above). In `Transition`, answer by the PD rule (the source
    restarts negotiation: treat it as a fresh list).
  - Validate: host tests in `tests/test_pd_sink*.cpp` (red first): 15 V held at PDO 3, re-announce 5/9/20 V -> Request
    PDO 1, never 20 V; re-announce 5/15/20 V -> Request 15 V at slot 2; re-announce in Transition -> a Request within
    tSenderResponse; `make gate`. Hardware: the splitter re-plan run above shows no unrequested level in the black box.
- ~~**Rd seek leaves before a slow source wakes (`slow-rp-wake`)**~~ completed: 5926abb; START and a plain `pd-reread` hold Rd on one line and wake the splitter (CUKTECH C3 and IQ4, 2026-11-10).
- **Passive pick on the wrong CC line** (2026-11-09, Anker 2-way splitter behind a Baseus 140 W). Fixed in d615f3e,
  partly verified: on hardware the Rd seek moved CC2 -> CC1 -> CC2 -> CC1 and ended cleanly with no source attached,
  and the re-read on the splitter got its 4 PDOs; the exact case (passive CC2 pick, Rp only on CC1) has not been caught
  live since the fix.
  - Validate: HID-powered K2, plain boot, splitter on the bottom port with the cable plugged so the source sits on CC1;
    `k2_remote pd-reread` logs `attach CC2`, then `[FUSB302] Rd seek: ... Rd moves to CC1` within ~200 ms, then
    Source_Capabilities and no detach. A charger plugged straight into the top plug and an inline phone show no
    `Rd seek` line. Evidence into `runs/<date>-rdseek/`.
- **Charger-test spoof list loses selection borders on scroll** (2026-11-09, user report): in step 2/3 (cable / spoof
  choice), scrolling down makes the selection squares lose their bottom or top border line.
  - Status: fixed in b9119fc, hardware check pending. The selection squares were drawn with plain fills, which go
    through the ContentViewport mapping; in a landscape rotation the 240->224 y squeeze can map a 1 px border line to
    zero physical rows, and which rows lose their top/bottom line moved as the list scrolled (the open row's focus
    expansion shifts the rows below it). The marker square is now drawn at its native size clipped to the viewport
    (`gfx_native_rect`/`gfx_fill_panel`, like glyph boxes), so all four frame edges survive in every rotation;
    ListView already repaints every visible row on a scroll step. Host render test `test_ui_ct_list_frame` scrolls the
    Cable-step list one row at a time to the end and back in all four rotations and pixel-checks every visible row's
    frame has all four edges (red before: 7942 wrong edge pixels in the landscape rotations, green after).
  - Validate (host, done in b9119fc): `tests/test_ui_ct_list_frame.cpp`; hardware: scroll the spoof list on the K2 end
    to end with `k2_remote press` and `k2_remote screenshot` each step; every frame closed, in a landscape rotation
    (1 or 3) where the host render reproduced it. Review 2026-11-09: portrait already rendered whole frames at the
    base, so a gap seen in portrait is a different cause and reopens this row. Follow-ups: a landscape pixel pass over
    the Tests step's Box3/Check squares; clamp the marker sub-fills to the clipped square (`kit.cpp` fill lambda).
- **Home screen fonts stretched or squeezed in landscape** (2026-11-09, user report; fixed in 1ab56e3, hardware check
  pending): on the Home page in a landscape rotation the glyphs looked stretched or squeezed compared with portrait.
  Cause: in rotations 1/3 the ContentViewport maps the 224x240 logical content onto the 240x224 panel box with a
  non-integer, non-square stretch (x 240/224, y 224/240); `home::paint` streamed the composed glyph rows through that
  stretch, while `gfx_text` already escapes it (native_rect origin, native size, Pause). The LCD MADCTL / address window
  in `src/drivers/lcd.cpp` is not at fault (no width/height swap).
  - Fix (done in 1ab56e3, `src/ui/home_cell.cpp`): when the viewport is stretched, paint() splits — fills, sweep,
    arrows and the warning keep the stretch; each Text item is re-streamed at its native pixel size (full glyph box
    mapped once via `ContentViewport::native_rect`, clip offset added in native pixels so partial hero-digit repaints
    stay on the same advance grid, streamed under `ContentViewport::Pause`, blended against the same text-less row).
    Glyphs now render at the same pixel size in every rotation.
  - Validate (host, done in 1ab56e3): `tests/test_ui_glyph_rotation.cpp` renders the same string ("20.04", hero font)
    through the home-cell glyph path in all four rotations and compares the tight glyph bitmaps (equal in every
    rotation, hence equal after rotating by 90 degrees), with `gfx_text` as a control, and compares the real Home
    page's hero ink mask on the native-mapped box across rotations. Red on ff426f8 (home-cell bitmaps 165x33 vs 154x36
    in rotations 1/3; hero mask 1837/6240 pixels off), green after. Hardware, pending: screenshots of Home in all
    four rotations, text the same size and shape.
  - Side effect: the fix shrank `home::paint`'s frame by 80 B, moving the worst main-loop path onto the ChargerTest
    chain; ff6c833 adds the matching RESOLVE rule (ResultGrid's `result_row_fn` callback) to `tools/stack_depth.py`
    so the stack gate resolves it again.
- **Home landscape: the third rule is cut and the info bars are empty** (2026-11-10, user report; branch
  `k2/home-landscape-fill`, hardware check pending): in rotations 1/3 parts of the Home lower half were overwritten by
  black fields; the info row 1 showed a dash in every state but a live session with a known USB link.
  - Cause: the W / Wh / Ah band and the info rows were `Field`s (`gfx_text`/`Field::draw`, `src/ui/gfx.cpp`) that fill
    their whole native glyph box with the background. In landscape the y squeeze (224/240) makes that box taller than
    the logical row, so the box overran the third rule (y194) and the divider; `draw_band_rules()` redrew only the
    divider and the split line. Red: 72 of 240 px of rule3 not `kRule` in rotations 1 and 3, in every state.
  - Fix (`src/ui/ui_home.cpp`): the band and the info block are one `home::Cell` (y144..239) with the rule, divider and
    split line as fill items and every text as an item, repainted per zone (W, Wh, Ah, row 1, elapsed, row 2) with a
    signature each; text composes over the structure and the written region is clipped to the cell, so no repaint can
    cut a frame line in any rotation. The ten `Field`s and their colour bookkeeping are gone (bss unchanged: the page
    arena is sized by the largest page); text +340 B against the base.
  - Fill: info row 1 shows `CC1/2 1.62/0.07V` outside a live session and `D+/D- 0.60/0.58V` while live with an unknown
    USB link (`home::format_lines`, pure, tested); a known link still shows `USB <link>`. Row 2 stays the contract.
  - Validate (host): `tests/test_ui_home_landscape.cpp` (frame whole in four rotations x five states, width changes
    9.999 -> 10.00 V and 99.9 -> 100.0 W, badge/protocol text changes with incremental == `resync()`, row 1 carries
    data); red on the base, green after. Renders in `runs/ui-homefill/{before,after}`. Hardware, pending: Home in all
    four rotations, no black patch, CC1/2 or D+/D- on the first info row.
- **Planned re-attach counts as a resume** (2026-11-09, fixed in 49dacbb, hardware check pending): the card's "resumed"
  counter was not masked after the planned reboot, so a clean 6 A run read as resumed once.
  - Fix: the planned re-attach writes its intent marker (`/rd.rec`, `src/core/rd_comeback.cpp`); the run journal's
    resume path reads it (`rdcomeback::planned_reattach()` -> `Runner::restore()`'s last argument) and does not count
    that resume (a separate `reattach_` counter; the card carries the planned re-attach as cable flags bit 7
    `kCableReattach`, "re-attach" in the footer, `"reattach":1` in the JSON).
  - Validate: host test (journal resume after a planned re-attach: resumed stays 0, after an unplanned VBUS loss: 1);
    hardware: self-powered CUKTECH 6 A run (PLUS boot, built-in CUKTECH 6A identity) ends with a card showing no resume.
- **Stale Rd marker** (2026-11-09, re-rated from "accepted for now": a bug when a real sink is behind the K2; fixed in
  6fe5019, hardware check pending): a bare
  unplug after a self-powered run leaves `/rd.rec`; the next plain boot read it and showed Rd. Measured on build
  b00178c (`runs/2026-11-09-rescan/bb1.txt`, matrix rows H6 / C4): Rd on CC2 from 30 ms, 12 K2 Requests over 3 s and a
  collision with the Pixel's own Request, not "0.5-1.5 s of Rd". The host-powered half is fixed on `k2/inline-passive`
  (a boot with a USB host or a 5 V aux rail never reads the marker); what stays open is a hub-powered boot without HID
  (no aux rail to tell it from a comeback), covered only by the downstream gates and the Link's foreign-evidence latch.
  - Fix: add a `.noinit` SRAM canary written with the marker; a comeback boot trusts the flash marker only when the
    canary survived (a short VBUS loss keeps SRAM long enough? if not, bound the marker by a boot counter instead).
    Measure first whether SRAM survives the comeback's dark period on this board.
    Done in 6fe5019: the canary (`rdintent::Canary` in a `.noinit` section, `link.ld`) is armed on every `/rd.rec` save
    and a cold plain boot trusts the record only when it survived this reset and matches it (`boot_mode`'s `canary_ok`);
    the decision table is host-tested both ways. Hardware must still measure whether .noinit SRAM survives the
    comeback's ~165 ms dark on this board; if it does not, the bound falls back to a boot counter (open).
  - Validate: host tests of the decision table; hardware: (a) the CUKTECH 6 A planned re-attach still comes back with
    Rd from the first instruction, (b) unplug after a self-powered run, wait 10 s, plug into HID only: `k2_remote
    bootinfo` shows no Rd at any time (SWITCHES0 notes without PDWN bits).
- **Both Rd for 0.13 ms at SW_RES** (2026-11-09, pinned path fixed in a605db3; plain-boot path fixed 2026-11-22,
  hardware check pending): the FUSB302 soft reset leaves the chip default `SWITCHES0 = 0x03` (both pull-downs) for ~0.13 ms
  until `SWITCHES0` is written again. On a pinned boot `init()` and `detach_reset()` use `PD_RESET` only; on a plain
  boot (`g_pin_rd == 0`), `init()` previously closed `PC14`/`PC15` before `SW_RES`, briefly exposing `0x03` onto the CC
  lines.
  - Fix: pinned/comeback boots keep `PD_RESET` only; plain boots now open `PC14`/`PC15` (`cc_switches(false, 0)`) before
    `SW_RES` and re-close them only after `wr(kSwitches0, 0)` clears both `PDWN` bits (`src/drivers/fusb302_cold.cpp`).
    `park()` (DFU teardown only) is unchanged.
  - Validate: host fusb302 scan tests asserting no `SWITCHES0` value with both `PDWN` bits on a pinned boot
    (`test_pinned_boot_never_soft_resets_so_no_rd_pair_at_sw_res`, green in a605db3) and no `PDWN` bit while `PC14`/`PC15`
    are closed on a plain cold or warm boot (`test_plain_boot_opens_cc_switches_during_sw_res`, not verified on hardware);
    `k2_remote bootinfo` notes on hardware show no `0x03`.
- **Self-powered source loss at the legacy -> PD boundary** (2026-11-09, Apple PD 2.0, step 16/49 on 091e80e): VBUS
  went away and the run stopped until a replug. The K2 takes no VBUS action there; the cause is unproven. Since 1e3b67b
  a self-powered run comes back by itself.
  - Fix: diagnosis first. Arm a trigger-frozen Black Box capture on VBUS loss (`pd_trace.py captures`), re-run the Apple
    charger self-powered, read what the K2 sent in the last 500 ms before the loss (a Hard Reset? a Request the source
    disliked? the legacy unit's D+/D- release?).
  - Validate: the capture names the trigger; then a fix that keeps VBUS up, or a CHARGER_QUIRKS pattern if it is the
    source's behaviour, and a self-powered Apple run that finishes with no comeback boot in `bootinfo`.
- ~~**Flaky host tests**~~ completed: 1feba0e; `make gate` green on every merge since.
- ~~**Wrong comment**~~ completed: 8f4acaf (k2_qr.py base45 comment).
- **Charger-test journal keeps its own row order** (2026-11-09, fixed in 5a0220f, hardware check pending): `charger_journal.hpp`
  `detail::plan_order` placed the 6 A hunt rows by its own rule when it rebuilt the steps on a resume: a third copy of the
  order the grid fix removed. The header (format 3) now carries the plan's order, written from the planner's step list
  (`Runner::steps()`, the same structure the grid uses since 98e2f39), and replay applies it verbatim.
  - Fix: rebuild from the planner's step list (the same structure the grid uses since 98e2f39).
  - Validate: host test resuming a journal mid-PD with Mi 6A rows: resumed step order equals a fresh plan's order
    (`test_a_resume_mid_pd_keeps_the_planners_step_order`, green since 5a0220f).
- ~~**A PPS row shows a probe after all its APDOs**~~ completed: dfc5918; one result row per APDO with the Mi 6A probe between them on hardware c700284 (CUKTECH C1).

## Specified work (not started)


- **Screenshots as a lighter format (later; user 2026-12-05)**: the Settings > Screenshot switch is gone and screenshots are always allowed (`k2/ux-1205`). Revisit the capture as a lighter format, e.g. ASCII / run-length text frames instead of images, for the shell, logs and QA diffs.
- **Cable-identity relay, inline (idea, 2026-11-29, user: "for later")**: the Xiaomi 55W bank (VID 2B01) raises PPS 5-11 V from 3 A to 5 A on the cable identity alone (spoof stats: 1 Discover Identity, 1 reply, no auth challenge). An opt-in inline mode would keep the K2 answering SOP' as the cable while a phone (OnePlus 15: PPS 11 V 5 A) negotiates SOP with the charger directly, so a phone that does not speak Xiaomi gets the raised offer. Not a two-sided PD proxy: one FUSB302, CC passes through. Open: a second e-marker in the path (the charger-side cable, or the phone cable's when VCONN reaches it) answers SOP' too and collides; 5 A needs a 5 A cable to the phone, usually e-marked; check whether the K2 passes VCONN to the other port; breaks the inline do-not-disturb rule, so opt-in with a warning; chargers that gate 6 A on the Xiaomi cable auth (FH22, CUKTECH C1) need the unproven auth answer. First step: K2 on the bank's top port, Xiaomi 6A spoof armed, OnePlus on a non-e-marked cable, low current: does the phone see the 5 A offer and request it?
- **PD Spec self-powered: survive the reset and resume the skipped checks** (2026-11-29): a K2 powered by the charger under test skips the Hard Reset, Detach and keep-alive Also covers the warm START cable re-attach (k2/pdspec-share), which a self-powered K2 skips today because the blink would reboot it; user 2026-11-29: "We'll need run resume later".
  checks ("self-powered") because cutting VBUS reboots it. Make the run survive: save the run state to flash before the cut, come back through the boot path, finish the
  cut check from the saved state and resume the rest (the PD Stress reboot budget and resume is the pattern, `docs/PD_SPEC_CHECK.md` "Reboot budget and resume").
- **PD Spec cable arming, self-powered K2** (2026-11-29): the host-powered case is done (17cd8f28: START re-attaches through the Ra mode). A K2 the charger powers keeps
  today's start (no re-attach, the cable rules off, a refused Ra mode said in the log): its blink would reboot it and PD Spec has no journal to resume from. Open: leave as is,
  blink and land on Review, or add a run resume.
- **PD Spec: decide the warm re-attach whose charger never asks the cable** (2026-12-08, `k2/pdspec-reattach`; user: keep A for now, decide later). After the re-attach gap and the one Hard Reset no SOP' request came. A) run on as Off with the toast `Cable not asked. Run as Off` (current); B) refuse START (`Cable not asked. Retry`, charger kept up); C) refuse only when a spoof is picked (same as B today: Off/3A never re-attach).
- **PD Spec: decide the self-powered K2 with a spoof picked** (2026-12-08, `k2/pdspec-reattach`; user: keep A for now, decide later; see the cable-arming row above). A re-attach would reboot it. A) run without the cable with the toast `Spoof not shown` and status reason bits (current); B) refuse START; C) switch the pick to Off and say so (`K2 on charger: cable Off`).

- **String packing (BPE-157 + `k2_strpack` section, 2026-11-24)**: replaced the parked `k2/strpack` dictionary+Huffman pilot (`PStr`/`Txt`, ~1.7 KB fixed overhead, ~140 cycles/char, +3.8 B/str callsite bloat) with byte-aligned, NUL-terminated recursive BPE-157 (`include/k2/core/strpack.hpp`, `src/core/strpack.cpp`, `include/k2/core/strpack_table.hpp`, `tools/strpack.py`, section `k2_strpack` in `link.ld`). `K2_P("...")` packs at compile time (optimal DP with first-byte bucketed rules, round-trip `static_assert`) and returns a plain `const char*`; low-level sinks (`gfx_text`, `gfx_text_rot`, `text_width`, `badge_text_bounds`, `fit_*`, `StrBufBase::put`, `Toast::show`, `diag::Out::s`/`cap`, `shell`/`shell_hw`, `fmt::vformat`, `logfmt::vencode`, `binlog`, `TextBuf`) detect packed pointers via `[__start_k2_strpack, __stop_k2_strpack)` (zero `Txt`/callsite type churn, ~24–28 cycles/char from Thumb-2 disassembly, 320 B table). Converted **1,362 unique literals** (`25,208 B` plain -> `15,094 B` packed + `320 B` table) across `diag`/`diag_screen`, `ui/text`, 19 UI `.cpp` files, `shell`/`shell_hw`/`lab`, `report_card_json`, `emjson`, `charger_test`, `drive`, `pd_interrogate`, `pd_sink`, plus trimmed `_sub_I_65535_0.0` (`2,064 -> 1,624 B`, `-440 B`) via `K2_BSS_ZERO`/`K2_BSS_INIT`: total net flash **`-5,556 B`** vs `7a3d0084` (`716,840 -> 711,284 B`, **`7,564 B` free** below `0x080B3000`; `303fab66` `-220 B` + `cc50dba3` `-4,380 B` + batch 3 `-956 B`; gate-verified including GCC & Clang ASan/UBSan, not verified on hardware).
- **Code compaction Waves 1 & 2 (`k2/code-compact`, 2026-11-25, verified on hardware)**:
  - **Wave 1 (`a4ebb6ea`)**: deduplicated the 80-step VOOC wake burst tables (`fc_engine.cpp` / `svooc_trig.cpp` -> `fc::fill_vooc_burst`), added compile-time-sized `K2_PSV` + out-of-line `strpack::assign_sv` and `string_view` overloads (inlined `char_traits::length` `-1,872 B`), moved UI dirty-hash `mix_u32` / `pg::mix_*` out-of-line in `K2_HOT_BLOCK` with padding-free `mix_pod` structs (`ConnectionPage::update` `-440 B`, `mix_u32` inlined `1,146 -> 0 B`), trimmed `_sub_I_65535_0.0` (`1,624 -> 1,520 B`, `-104 B`) via `K2_BSS_ZERO`/`K2_BSS_INIT`, and de-templated `StrBuf<N>&` / `SmallField<N>::draw` helpers to `StrBufBase&` / `FieldBase` (`-1,360 B` net).
  - **Wave 2 (`38bf2187` + `8fe52a02`)**: compacted `remote_proto.hpp`/`remote.cpp` (nibble-packed `kCmdGroupTable` dispatch, shared `[[gnu::noinline]]` reply/chunk/spec/CAS helpers, `noinline` kept only on multi-caller `Remote::*` methods), `src/pd/diag.cpp` (`consteval`-packed 8-bit bytecode table for `diag::line` `-2,220 B`, `U8Rule` tables for `diag::evaluate`, factored `Analyzer` helpers), and `charger_test.cpp` + `ui_charger_test.cpp` (split `Runner::poll_impl` `12,052 -> 3,716 B` into phase handlers, table-driven `plan_unit` `-648 B`, shared `[[gnu::noinline]]` UI helpers + `K2_PSV`) (`-2,732 B` net; `-4,092 B` cumulative vs `0a06cf5f`).
  - **Verification (`37fe266f`, merged with `public` `0edbdbc3`)**: shipping `app_size` **`706,864 B`** (**`11,984 B` free** below `0x080B3000`, `346` erase sectors); full 11/11 gate passed (ARM `-Werror`, invariants, stack `7,036 B` / `11,484 B` PSP free, hot block `191,888 B` / `52,796 B` headroom, `check_strings.py`, C++/Python tests, g++ & clang ASan/UBSan); on-device `make perf-check` (`K2_SELFTEST=1 K2_PDSPEC=0 K2_WEBUSB=0`) **24/24 passed** with zero regressions (`scale_div -2.6%`, `sweep_sum -2.1%`, `rd_slow -19.2%`, `text_aa -2.0%`); `tools/hw_smoke.py` passed all 15 functional checks on K2 (flash, ping, 20 s log no `[FAULT]`, INA226/VDD/temp, all 7 page screenshots, remote presses, fake PDOs).

- **Report cards: store the full per-step results** (implemented `k2/card-steps-impl` `20d3d629`, integrated on `k2/pd-audit-card-steps`, fixed in `ad1386e6`, 2026-11-26; **verified on hardware** `1.3.0-199-ad1386e6`: Card #28 stores 39/39 steps, `cards steps 28` plain & JSON, ResultGrid + Group sheet, single-QR `#2c.` with 39 steps decoded by `k2_qr.py decode-link`).
  - Codec (`report_card_steps.hpp/.cpp`): lossless bit-packed steps (minimal `widx` width, 2-bit common verdicts, 20 mV `prev.mv` delta, `prev.ma` repeat). Measured QR fit (`kMaxRecord = 659 B`, QR v21-L = 929 chars): `pd-only` (7 steps) **52 B** -> v2 rec 137 B / 233 chars (**QR v10**); `example-26` (26 steps) **139 B** -> v2 rec 236 B / 365 chars (**QR v12**); `realistic-112` (112 steps) **390 B** -> v2 rec 487 B / 700 chars (**QR v18**); `repeated-112` **503 B**; `worst-case` (112 steps) **1184 B** (`<= 1272 B` `packstore::kMaxData`).
  - Storage (`report_card_store`, `report_card_hw`): separate packstore record `card_no | 0x8000` (`kFormat` 13 -> 14, `kMaxStepCards = 16`, rename/repeat keep it, delete/evict remove both, staged in `/rc.stp`).
  - UI (`result_grid_row.hpp/.cpp`, `ui_charger_test.cpp`, `ui_cards.cpp`): shared `ResultGrid` row painter; `CardsPage` decodes steps into its page-arena `steps_` buffer (~0 `.bss`) and hides `"Per-step results are not stored"` when steps exist.
  - Share / Remote / JSON / Tools: single-QR v2 card link includes steps when fitting `kMaxRecord` (659 B); `Cmd::Cards` op `5` (`kCardsSteps`, chunked); `render_json(..., steps, ...)` `"steps"` array; `tools/report_card.py`, `tools/k2_qr.py`, `tools/k2_remote.py`, `tools/web/k2proto.js` updated.

- **Specs & offers: read a cable-limited EPR charger with the spoof** (2026-11-24; built 2026-12-03 on `k2/link-epr`, see Verified on hardware "Link: CABLE 3A pill and Read as EPR cable").

- ~~**Charger test "Offers" depth**~~ removed (user decision 2026-11-21, k2/test-layer-reads): the Offers level (3b66351c, dc9a2eda,
  f3693009) and its cable rule are gone; the Depth row is Light, Medium, Deep again. Light plus the PD pick lists the offers.
  Wire value 3 stays reserved: an old card/journal that carries it decodes (card "Old", journal replans as Medium).
  Inline rule (every level): with the inline latch set START is refused ("load attached"), a latch during START's wait
  cancels it and puts Rd and identity back; nothing transmits, presents Rd/Ra, turns on VCONN or enters EPR.
- **HID-cable loop: the loop probe** (user decision 2026-11-11). Topology: the K2 on a charger, a cable from its PD-bus
  port back into its own left (HID) port, so the HID port's VBUS follows the PD bus. The 5 V lock half is built (see
  "Not verified on hardware"); the probe is not started.
  - Probe: an on-device lab that, at 5 V, reads what the loop cable shows (VBUS and GND drop under a K2 current step,
    D+/D- continuity through the HID PHY's line state, the CC wire through the HID port's Rd, the e-marker) and shows
    the raw dump as a QR record for host decoding (`tools/k2_qr.py`), kept on flash for `k2_remote` later.
    **Built and host-tested (branch k2/loop-probe), not verified on hardware**: Tools > Loop probe, `k2_remote.py
    loop-probe` (0x57), the LOOP share type; docs/LOOP_PROBE.md (steps, readings, limits, hardware test plan). The HID
    port's own Rd is not switchable, so the CC step drops the K2's own Rd on the PD-bus side one line at a time instead.
- **Ripple viewer, on the K2 and on the web page** (user decision 2026-11-11: both views, fast and slow time scales).
  - Fast scales: the PA1 capture (AC-coupled, 512 samples, sample-time codes 0..7 = 1072..60 kS/s, a 0.48..8.6 ms
    window); a time/div selector maps to the codes; auto V/div; p-p, RMS and the dominant frequency from the `k2::ripple`
    stats module (step 2 of "Ripple: calibrate PA1" below).
  - Slow scales (10 ms..10 s): INA226 VBUS in the transition capture's fast mode (`power::fast_begin`, a value every
    ~280 us, the current reading is stale meanwhile), decimated to the screen. Does not need the INA226 sampling plan.
  - Needs first: the PA1 calibration (step 1 below, TOPADRE 65 W at 20 V) so the fast scales read mV.
  - UI: a Tools page (k2-micro-gui: lab first, the user picks the design); the web Ripple card gains time/div and stats.
  - Shell: the capture and stats reachable over `k2_remote --json` (shell-first rule).
- **Battery efficiency recorder**: merged (k2/battery-eff, 2026-11-13), built and host-tested, NOT hardware-verified.
  Spec and behaviour: `docs/BATTERY_RECORDER.md`. (User decisions 2026-11-11 and 2026-11-12: three modes Charge /
  Discharge / Round trip, wirings same port or moved, running in the background; since the ring (2026-11-20) its screen is
  ring page 9 "Battery".)
  - Per phase Wh and mAh in and out plus time; Round trip efficiency = Wh out / Wh in. Its own signed integrator
    (`k2/battery/battery.hpp`), so the same-port discharge counts the reverse flow; `EnergyMeter` is unchanged.
  - Phase end: under 50 mA for 60 s (settable, RAM-only) or by hand; a 60-point downsampled V/I curve; a 246 B record.
  - The newest 3 runs on flash (`/bt/<id>.rec`, the `/bt` pair, 2 blocks; root files of older firmware move there at
    boot), written at phase boundaries and
    every 10 s while a phase measures (in place, `Fs::rewrite_file`; record v2, 250 B); a warm reset resumes from the
    `.noinit` checkpoint (preferred), a cold boot resumes the measuring phase from its last save (resumes + known gap
    seconds stored; the off time and up to 10 s before the cut are not measured). An end/finish is final once written.
    Built and host-tested on k2/battresume (932a34e7, 2026-11-24), NOT hardware-verified. Own directory
    (k2/battresume, 2026-11-24): 72 erases/h of the /bt pair, ~380 B/save, root never erased, 24 h: 5 blocks levelled,
    no superblock expansion. K2_PDSTRESS=1 builds with every store at cap are now 2 blocks short (only /jr misses).
  - Shell `k2_remote.py [--json] battery status|start|end|next|finish|config|list|read|continue` (CMD_BATTERY 0x58), QR share
    `BATT`, `k2_remote.py page battery`.
  - Continue (user 2026-11-25): `Continue run` (arm + confirm) under an ended run's facts and in Saved runs > the newest
    run, `battery continue [id]` (wire op 8): reopens the newest run's last phase, totals kept, one resume + gap, end rule
    disarmed until the current returns. k2/battcont (104bd71a, a8354d65), host-tested, NOT hardware-verified. Validate:
    end a charge by hand, Continue, Wh in keeps growing from the old total; power-cut after a continue resumes it.
  - Validate on hardware: a short charge of a power bank from the bench charger (Wh in against the Home Wh counter),
    a same-port round trip into a resistive load, a warm reboot mid-phase (`[BATT] boot resumed`), a power cut
    mid-phase (`[BATT] boot continued`, totals within 10 s of the cut, `battery read` shows the resume), heartbeat `stack_free` with the Battery page open.
  - **Battery efficiency test** (planned 2026-11-18, not run yet; no record exported). A real bank, two runs:
    1. Discharge, wiring moved: the full bank (10K / 100 W) on the K2 input, the laptop on the output (forward = out).
       Load: `runs/battery/load-loop.sh` (the sanitizer pass in a loop; `touch runs/battery/STOP` ends it). The phase
       ends by itself when the bank stops (|I| < 50 mA for 60 s); the K2 writes `/bt/<id>.rec`.
    2. Charge: the bench charger on the input, the emptied bank on the output (forward = in), until the bank stops.
    - Efficiency = Wh out (run 1) / Wh in (run 2), against the bank's rated Wh. An inline meter (UC96) on the HID cable
      checks the K2's own draw.
    - Export each run as soon as it ends: `k2_remote.py --json battery read <id>` into `runs/battery/` (the flash keeps
      only the newest 3 runs). Pass: both records complete (not `Cut short`), Wh within the meter's tolerance of the Home
      Wh counter, no reboot, `stack_free` above its floor.
    - Run 2026-11-24/25 (runs/battery): discharge id 3 (30.994 Wh out, v1 record with the energy in its "in" column),
      charge split over ids 4 + 5 (36.880 Wh in), a later charge id 6 (19.404 Wh). Separate runs, so no round-trip
      efficiency was shown.
  - Efficiency of separate runs (user 2026-11-25, k2/batteff): Saved runs heads `84.0%  #3-5` / `30.99Wh out / 36.88Wh in`
    (view::pair: the newest charge or discharge stretch, runs summed, against the other kind's stretch before it; a round
    trip ends the scan, a cut-short run voids it, empty runs are skipped); `battery list` / `read --all` add
    `battery_pair`. Version 1 records read each phase's energy from its own column (the pre-05313146 swap). Synthetic
    host test `test_battery_synth` (closed forms, real-curve replay within 1.5 %). Cut texts fixed: Saved runs note,
    measuring identity line, round trip between line (fit_data cuts were not failing the walk). Host-tested, NOT
    hardware-verified. Validate: `battery list` on the K2 with runs 3..5 kept -> 84.0 %; Saved runs top in all rotations.

Features the user asked for on 2026-11-09, specified for a later implementer. Partial work of a stopped agent is on
local branch `k2/power-levels-wip` (f8226a4: clock/systick/crm/fusb302/power_monitor edits, unfinished, not built);
reuse it or start over. The measured ladder is from the lab op on local commit 5d83a3f.

Measured draw on the HID port at 5 V (inline meter, 2026-11-09):

| Level | State | Draw |
|---|---|---|
| 0 | full speed (240 MHz), panel on | 0.58 W (~114 mA) |
| 1 | panel off | 0.38 W |
| 2 | HCLK /512 on the PLL | 0.076 W |
| 3 | HICK /512, PLL and HEXT off | 0.053 W |
| 4 | + peripheral clocks off | 0.051 W |
| 5 | + FUSB302 POWER=0x01, INA226 power-down | 0.038 W (~7.5 mA) |

- **Idle sleep in the main loop** (largest saving: the 240 MHz core is ~0.3 W of the 0.58 W).
  - Do: when a main-loop pass finds nothing to do, `WFI` until the next SysTick or IRQ. The FUSB302 INT pin must wake
    the core (EXTI) so a Source_Capabilities is still answered inside tSenderResponse (24-30 ms); USB servicing and the
    1 ms button sampling must keep working.
  - Validate: host tests unchanged; hardware: meter on the HID port shows the full-on draw falling (target: well under
    0.5 W with the panel on); CUKTECH and Apple charger runs pass as before with Request latency in the Black Box still
    ~2 ms after the caps; USB screenshots and `k2_remote` keep working.
- **Backlight brightness** (PB7 `pins::lcd_bl` is a plain GPIO today).
  - Do: drive PB7 as TMR4_CH2 PWM (verify the pin mux in the repo's AT32 tables) at 20 kHz or more; Settings
    "Brightness" slider with 5-10 steps, stored in prefs, applied live; full = today's level.
  - Validate: host tests for the setting; hardware: each step visibly different, no flicker on a phone camera, no
    audible whine; meter shows draw falling with brightness.
  - Status 2026-11-18 (k2/idle-power, built only): PB7 is TMR4_CH2 PWM (inferred from the F1-family pin map; check that a
    brightness step changes the K2's own draw), Settings > Display > Brightness in 10 % steps, `k2_remote.py power` (0x37).
- **Screen timeout (powersave)**.
  - Do: Settings "Screen timeout" Off / 15 s / 30 s / 1 min / 5 min. After it, dim to a low level, then backlight off
    after a further period (document the choice). Any button wakes the screen and that press does nothing else. A running
    charger test only dims, never turns off.
  - Validate: host tests of the timeout state machine (dim, off, wake, the wake press swallowed, a running test never
    off); hardware: each timeout value observed, START is never pressed by a wake press.
  - Status 2026-11-18 (k2/idle-power, built only): `k2::idle` machine Active -> Dim (30 %, 60 s) -> Off (300 s), host-tested.
    With VBUS present it stops at Dim. Off = panel sleep, painting stopped, AHB /4 (60 MHz; /16 is excluded, APB would fall
    under the inferred USB minimum). Settings > Display sets brightness, Dim after and Screen off after; the dim level is
    remote-only. Remote 0x37: `k2_remote.py power [--brightness N] [--dim-brightness N] [--dim-after S] [--off-after S]
    [--force auto|active|dim|off] [--hclk auto|1|2|4|8] [--wake-on-remote on|off]`.
- **Low-power level API and lab op** (from the experiment's ladder).
  - Do: a `k2::lowpower` module with `enter(Level)` / `leave()` that restores clocks, peripheral clocks, FUSB302 POWER,
    INA226 config, LCD and USB; `k2_remote power-level N [--hold S]` and `--steps` (the old 6 x 6 s ladder for a meter).
    Document per level what still works (USB, I2C, PD response, measurement, ADC, buttons, display, flash writes,
    logging), each marked "derived from code" or "measured". Candidate uses for the user to pick from: power-bank
    auto-off threshold tests (the K2's own draw no longer keeps a bank awake), duty-cycled long logging, a standby
    state. Not a use: riding through a VBUS dark (hold-up was infeasible even at level 5; the comeback marker handles
    VBUS loss by rebooting).
  - Validate: `make gate`; hardware: each level entered and left 3 times with the meter reading the table above
    (+-10 %), USB and the display back after every `leave()`, PD contract still held at levels where PD is claimed to work.
- **CPU frequency plan** (no implementation yet).
  - Do: a costed plan in the docs. Facts to confirm: PLL input 4 MHz x up to 64, AHB /1 to /512; USB needs exactly
    48 MHz (today PLL 240 MHz / 5) or the HICK 48 MHz with ACC (`crm.hpp` mentions the gates), which would free SYSCLK.
    List the compile-time 240 MHz users that a runtime change must convert (`systick::kSysclkHz`: SysTick reload, the
    bit-banged I2C timing, the D+/D- DWT edge timing, LCD delays, flash wait states).
  - Validate: the plan names every `kSysclkHz` user (a `git grep kSysclkHz` count matches the list) and the USB clock
    option chosen, with the draw at 48/72/96/120 MHz to be measured when implemented.

- **Who's attached: one survey owner, run on Refresh** (decided 2026-11-09: active queries only on Refresh; since 2026-11-23 one
  exception, the attach's auto read, see Status).
  - Today (mapped on be58a25): the page (`src/ui/ui_connection_page.cpp`) only shows what passes on the wire. Nothing
    it runs sends a source Discover Identity (only Identify, the lab `pd-reread` and the charger test's probe do);
    `ext()` (Manufacturer_Info, Source_Cap_Extended), `epr_info_list()`, Discover Modes and the cable's SVIDs/modes
    are collected elsewhere but never shown; `pd::Sink::request_epr_info` has no internal caller although its comment
    says "once per attach"; Refresh (`fusb302::rescan`) clears no caps, so the old list shows until the re-announce;
    the comment on `set_proactive_discover` (pd_sink.hpp) says default OFF while the member defaults ON. An empty row
    cannot say why it is empty.
  - Fix: a `pd::Survey` (pure plan + status table in a host-testable header; the driver runs it through the sink's
    single message gate, reusing `pd_reread`'s sequencer rather than a third copy). One ordered plan per Refresh:
    caps (Get_Source_Cap without a VBUS dark; the bridged CC cycle of `k2/rescan-bridge` as the fallback), source
    Discover Identity -> SVIDs -> Modes per known SVID (bounded), Get_Source_Cap_Extended and Get_Manufacturer_Info
    (PD 3 only), EPR_Get_Source_Cap in SPR mode (only when PDO 1 is EPR-capable), the cable (sniffed first; the VCONN
    SOP' read only standalone), the sink (passive; Identify stays a confirmed action). Every field carries a status:
    Got / NotSupported (Not_Supported or Reject) / NoAnswer / Blocked(reason: inline sink, charger test, Xiaomi chain,
    PD 2.0, no VCONN path) / NotAsked. Attach stays passive (no unsolicited VDMs). Refresh clears the source view
    first and fills it as answers arrive. Fix the proactive-discover comment to match the code.
  - UI: rows show the status instead of a blank ("not supported", "no answer", "inline: blocked"); while any field of
    the open tab is NotAsked, the status bar reads "OK > Refresh to read all" (one message, same on every tab); a
    Refresh shows progress ("Reading 3/7") and ends with "Read: 5 got, 2 not supported". New rows for Manufacturer
    (Source tab), Modes (Source/Cable Proto), EPR list; the page does not scroll today: fit them in tab rows or a
    second page per tab (k2-micro-gui rules).
  - Validate: host tests for the plan order, the gating (inline / charger test / Xiaomi chain / PD 2.0 skip their
    steps with the right Blocked reason), status mapping (Not_Supported, Reject, timeout), and that nothing active is
    sent before Refresh (red before green); render tests for the hint and status rows; `make gate`. Hardware: Baseus
    140 W, CUKTECH 10 and Apple on the bottom port, HID connected: open the page (no TX in the black box until
    Refresh), Refresh on each tab, every row Got or a named status, black box shows one message in flight at a time
    and no VBUS dark on the PD sources; Xiaomi charger: the 6 A chain still completes after a Refresh.
  - Status: **built, hardware check pending** (branch `k2/survey`: 98bd8e9 Reread gains Modes, Manufacturer_Info, survey
    order and pacing; c171604 `k2_remote pd-reread` numbering; 2930f1b pure `pd::Survey`; c9b9de5 glue through the sink
    gate; 50a2078 UI). Details: Source tab pop-up item "Details" opens the second page (Caps, Mfr, Ext, SVIDs, Modes,
    EPR); Refresh is the last item of the Cable and Sink pop-ups. Decided 2026-11-09 (user): the sink's once-per-attach
    proactive Discover SVIDs (`pd_sink.cpp`, default ON) stays, the one exception to "attach stays passive": it starts the
    Xiaomi 0x2717 chain that unlocks 6 A offers without a Refresh. Open: the Cable field is a check of the sniffed
    e-marker, not a VCONN read.
  - **Auto read on attach** (2026-11-23, branch `k2/auto-read`, **built, not verified on hardware**): once per attach,
    800 ms after Ready, only when the K2 owns the contract (it sent the Request; sink Ready, caps held this attach, no Xiaomi
    chain pending) and `Ui::auto_read_block()` is clear (no inline latch, tool, spoof, Ra mode, legacy or identify run). It
    runs the survey's Wire and EPR steps: Discover Identity, SVIDs, Modes, Source_Cap_Extended and Manufacturer_Info (PD 3),
    EPR_Get_Source_Cap in SPR mode. No Get_Source_Cap, no cable read, no reset, no EPR entry, VBUS never moves. The Charger
    tab rows fill as answers arrive. Load current or a foreign Request (inline latch) or a tool starting
    stops it at once; the rest reads `Inline: blocked` / `Charger test`. A skipped attach (passive link, tool, inline at the
    first Ready) keeps `Not asked` and the hint `Not asked: Reset & re-read`. A read cut by a session change blocks the next
    attach's auto read for 5 s (loop guard for a charger that resets on the questions; its behaviour is unverified).
    Pure `pd::AutoRead` (`test_pd_survey`), glue `core/survey.cpp`. Validate on hardware: plug a PD charger (K2 owns the
    contract): the Charger tab fills and shows the vendor, one pass per attach; plug a load behind it (inline) and confirm the
    read stops; a charger test started mid-read aborts it; a Reset & re-read press mid-read waits for it (Busy, as for any
    survey); no VBUS dip in the black box. The twin-rail chrome paints no bottom bar: the progress and the summary show as a
    toast (`Reading charger n/m`, then `Read: ...`), the rows show the words (`Asking...`, `Not asked`); the
    `Not asked: Reset & re-read` hint lives in the (unpainted) status line only.
  - **Wake a sleeping charger by itself on the Charger overview** (2026-11-23, branch `k2/wake-page`, **built, not verified on
    hardware**): seen with the K2 on the PC (HID) and a PD charger on the top port after a K2 reboot: Rp on the line, VBUS
    held off (standby signature), no Rd of ours (Wake sleeping port OFF), so no contract and no auto read; the Charger tab
    read `Ready / Not asked` until Reset & re-read. Now, with the Charger tab of the overview open and the debounced
    `PortSense::SourceAsleep` confirmed by the facts of that tick, and held 600 ms, the page runs Refresh's path once (`Ui::rescan_source()`:
    the CC cycle plus the survey hook; toast `Waking charger`); the woken attach is a new session, so the auto read runs
    once on it (`Reading charger n/m`). Only on that tab and view, never while `Ui::auto_read_block()` holds (inline, tool,
    Ra mode; a spoof armed: the wake presents it, `Ui::present_armed`, 2026-12-03), not in Actions / Spec / other tabs. No loop: a wake that gets no VBUS is not retried until the port
    state leaves asleep and returns at least 15 s after the try (a return sooner is the cycle's own blip, swallowed), or the
    page is opened again (3 wakes in a row without a charger attaching, then only a reopened page); a manual Refresh / Reset & re-read takes the episode too. Global idle behaviour and the Wake
    sleeping port default are unchanged. Pure `conn::AutoWake` (`test_ui_connection`), page glue
    `ConnectionPage::auto_wake` (`test_ui_connection_page`). Validate on hardware: the setup above, reboot the K2, open
    the Charger overview: `Waking charger` then `Reading charger n/m`, one wake and one read, vendor shown; a charger that
    stays dark gets one try (no repeated cycles in the log: one `source asleep: waking it` line per episode); a load behind
    the K2 or a charger test blocks it. Open: a real replug within 15 s of the try is swallowed (reopen the page); a sub-page pop re-arms the wake (`enter()`);
    the CC cycle blocks inside one paint tick (as Refresh does); a refused rescan stays silent and spends the episode;
    the single-read after the woken attach is by reading only (no automated test); skipped while the direct-plug line trial is live.
    **Superseded in part by `k2/wake-any` below: the CC cycle this entry used (`rescan_source()`) cannot wake a power bank in DRP idle.**
  - **Wake anything dark on the Charger overview; Rd instead of a CC cycle** (2026-11-23, branch `k2/wake-any`, **built, not
    verified on hardware**): the Baseus 100 W bank idles at VBUS 0, CC1 8 mV, CC2 1.55 V, D+/D- 1.61/1.69 V: no standby
    signature, so it was `NoCharger` and never woken; and the wake-page wake (a CC cycle) could not wake it anyway, while the
    remote's `pd-reread` (`fusb302::reread_start`: presents Rd, then reads) wakes it every time. Now `conn::wake_candidate`:
    VBUS dark with a monitor, no inline / sink evidence, `NoCharger`, `SourceAsleep`, `ChargerWaiting` or `DualRolePort` (the bank idles as a DRP: our Rd makes it source) (so an empty port gets one try too: the
    empty bias net reads CC2 1.64-1.71 V, no level separates it from the bank), no idle Rd hold of Wake sleeping port on a line (`fusb302::idle_wake_line()`), and `Ui::auto_read_block()`
    free. `Ui::wake_source()` runs it: no contract + VBUS dark + not inline = `reread_start` (Rd) + the survey hook, else
    `rescan_source()`; every "wake + read" caller takes it (`Action::PdRescan`: the page's auto wake, Refresh, Reset & re-read, Tools Reset link, the remote's `action 1`, the Hard Reset fallback); `rescan_source()` is left only for a lit rail, a live contract (Get_Source_Cap), inline and a driver refusal. A K2-sent sink Hard Reset on a
    Ready contract arms `pd::HrRecovery` (`Ui::hr_recover_poll`): VBUS still dark after 1.96 s (tPSHardReset + tSafe0V + tSrcRecover +
    tSrcTurnOn; 2.39 s out of EPR) = one `wake_source()` (a bank answers the reset by dropping VBUS and sleeping). Inline untouched.
    One wake per page open, plus one per replug: `AutoWake` re-arms on an attach edge (empty port, then a waiting Rp / DRP toggle /
    standby signature / lit rail) seen outside the K2's own Rd, re-read attach + linger and a 3 s settle, so the release of a woken bank is
    no replug; at most 3 auto wakes per page open (a port that flips by itself). The survey's auto read waits while the driver's own re-read runs (`AutoIn::reread_running`). Tests: `test_ui_connection`
    (`wake_candidate`, `AutoWake` replug / own release / cap), `test_pd_passive` (`HrRecovery`), `test_pd_survey` (deferral), `test_ui_connection_page` (bank,
    empty port, no loop, ring pass, inline, HR fallback, Rd path vs rescan, each caller), `test_fusb302_scan` (real driver: Rd after a
    Hard Reset that took the Rp away, empty port bounded and released). Size +348 B text, +16 B bss vs e3b96127. Validate on hardware: bank on the
    top port, K2 on the PC: open the Charger overview: `Waking charger`, the bank wakes (Rd), 6 PDOs read; empty port: one toast, `NO
    CHARGER`, no repeated Rd; bank idling as dual-role-port and a charger-waiting brick: one `Waking charger`, PDOs read; after a wake that
    worked, the ~30 s release brings no second toast; pull and replug the bank within 15 s: one more wake; Reset & re-read on a K2-owned contract with the bank: Hard Reset, VBUS drops, wake within ~2 s
    (`[UI] link reset: VBUS did not come back`), the read completes. Open: the survey's auto read may be refused while the re-read's
    own run is active (`[SURVEY] wire refused`; the re-read itself still fills the rows), the Rd made by the wake is released by the
    re-read, ~30 s after it; a bank that flips between an empty-looking idle (CC1 0 / CC2 1.55 V) and its toggle by itself reads as a replug (capped at 3 per page open); a source that keeps its Rp through the K2's Hard
    Reset leaves the attach held, so `reread_start` refuses and the fallback is the rescan's CC cycle (it recovers by itself: the
    recovery only fires on a dark rail); a bank swapped for one that idles empty-looking (no toggle, no Rp) shows no edge and needs Refresh.

- **Ripple: calibrate PA1, then show it** (the capture works; its scale is unknown).
  - Seen on hardware (2026-11-09, HID power only, no charger, `runs/2026-11-09-ripple/`): `k2_remote ripple` returns
    512 samples at every sample-time code; mid-scale ~2056 counts (AC-coupled bias), floor 44-47 counts p-p at code
    0 (1072 kS/s), 3 (366 kS/s) and 7 (60 kS/s). The floor is the same at every rate, so it is ADC/board noise.
  - Step 1, calibrate (hardware, no code): TOPADRE 65 W on the bottom port, HID connected, hold 20 V unloaded
    (`k2_remote pd-reread --wait 10`, then request the 20 V PDO) so the charger runs in burst mode
    (`burst-mode-ripple-at-20v`: ~1 V swing, INA sigma ~0.70 V). Take `ripple --code 7 --png` (8.6 ms window, whole
    burst cycles) and `--code 3` several times, and the INA samples over the same seconds (`k2_stream.py record
    --kinds power=50`). Counts per volt = PA1 p-p counts / INA p-p volts; repeat at 5 V and 9 V on a second charger
    to check it is linear and level-independent (AC coupling: the bias must not move with the level). Note the
    coupling's low corner if slow bursts look sagged (droop across the window). Record the factor and the floor in mV.
  - Step 2, firmware: a pure `k2::ripple` stats module (p-p, RMS, dominant period from zero crossings of the
    mean-removed signal, floor subtraction; mV from the step-1 factor as one named constant) with host tests on
    synthetic waveforms (sine, burst, noise-only -> "below floor").
  - Step 3, UI: on the Detail (or Lines) page a ripple readout (mV p-p, frequency) refreshed on demand or every few
    seconds (a capture pauses the ADC scan: keep it short and never during a transition capture); "< floor" when under
    the noise. The k2-micro-gui skill applies.
  - Step 4, charger test: a ripple figure per fixed PDO row, taken after the level settles, reported in the journal and
    card as information (no pass/fail until a threshold is agreed).
  - Validate: host tests for the stats (red before green), `make gate`; on hardware the TOPADRE 20 V reads a p-p within
    20 % of the INA's swing, HID-only reads "< floor", and a charger-test card shows a ripple figure per fixed PDO.

- ~~**PPS coverage: floor, 20 mV steps, accuracy spread**~~ completed: f733009 + 91a9839; step walk (CUKTECH C1, IQ4), spread (card 55: +10..-49 mV) and floor (IQ4 3.3 V -> 3285 mV) verified 2026-11-10. Open: the floor's fail shape needs a source that floors; `cards show` spread print fixed in 45f170e, hardware check pending. Step walk follow-up (2026-11-10, `runs/2026-11-10-pps13/`): one run failed a good charger "steps ignored" because its output creeps 20-36 mV for ~2 s after each step, so a single move can read <= 0; the walk is now judged by the 5-step total (100 +- 20 mV) and the slope over the six levels (10..30 mV/step), and only a jump of 40 mV or more fails a single step (pattern `pps-output-creep`): fixed in b1c3b7d, hardware check pending.
- **PPS deep sweep, a separate entry in the charger-test Tests list** (2026-11-10, user decision; after the coverage row
  above; fixed in 64c0ba5, hardware check pending). **The default from 2026-11-14 (user decision, branch k2/pps-sweep) until the test levels, which moved it to Deep (below):** the
  session's default run swept every PPS APDO, split at 5 V: the part from 5 V up right after the APDO's own
  min / max / step rows (Pd, also self-powered), the part below 5 V in PdLow (external power); opt-out: the Tests list line, `k2_remote charger-sweep off` (Cmd 0x0F), `ct_start.py --no-sweep`. The AVS sweep below
  stays opt-in. **Since the test levels (k2/ct-level): Deep only.** Medium, the default level, runs no deep sweep; Deep runs the PPS and the AVS sweep (open decision: the brief's "Deep = Medium + PPS sweep" over the 2026-11-14 default). Order and opt-out: `docs/CHARGER_TEST_FLOW.md`. Originally opt-in, never in the default preset: every 100 mV across each PPS
  APDO, 1 A (AVS: the row below), Accept + PS_RDY + measured VBUS per point, results as a compact error-vs-setpoint
  strip on the results tab and the card (min / max / worst error and where, plus the peak delivered level and a
  fold-back: a steady out-of-band point is recorded, not a stop - "peak 19.75 V at 19.9 V, folds back to 19.42 V
  from 20.0 V" on the FH22; the fold rule is the shared `k2/pd/prog_track.hpp`, also the PD Spec `pps_track` / `avs_track` checks). Long by design (about 77 points for 3.3-11 V, about 180 for 3.3-21 V), so the Tests
  list shows it as its own line with a point count. Stops at the first lost source (pattern handling as the other PPS
  rows). Validate: host tests for the point plan and the summary; hardware: one full sweep on a working PPS source,
  no reboot, journal intact. FH22 evidence: `docs/CHARGER_QUIRKS.md`,
  `runs/2026-11-10-merge2-hw/fh22-sweep.tsv`.
- **AVS deep sweep, its own entry next to the PPS sweep** (2026-11-10, user decision; built on the PPS sweep's engine;
  fixed in 9e10342, hardware check pending). Opt-in, never in a preset: every 100 mV (the AVS Request granularity) across the SPR AVS range (9-20 V) and, with
  EPR entered, the EPR AVS range (15 V up to the APDO top, capped at this K2's monitor ceiling - 36 V here, per-device;
  48 V is skipped as "above the K2's monitor"), current at or below the APDO's PDP-derived limit and never above 1 A
  for the sweep, Accept + PS_RDY + measured VBUS per point. EPR needs what the EPR rows already need (an EPR 50 V 5 A
  identity: the spoof or a real EPR cable, and EPR mode entry; refused otherwise with the existing EPR skip reasons).
  Same results strip and card summary as the PPS sweep (min / max / worst error and where), same stop-at-first-loss,
  journal resume and keep-alive rules (EPR mode needs its EPR_KeepAlive). Tests list line "AVS sweep" with the point
  count (about 111 points SPR, about 211 EPR to 36 V). Validate: host tests for the plan (SPR only, SPR + EPR capped at
  the ceiling, no AVS offered = the entry is hidden), the summary and the keep-alive; hardware: a full SPR AVS sweep on
  an AVS source (Baseus FH22, UGREEN Nexode Air 65 W) and an EPR AVS sweep to 28 V with the EPR spoof (Baseus 140 W).
  Same peak / fold-back reporting as the PPS sweep. Host-side reference (2026-11-10, Baseus FH22, AVS 9-20 V 5 A only
  with a 5 A identity, `runs/2026-11-10-merge2-hw/fh22-avs-sweep.tsv`): all 111 steps follow, offset -94 mV at 9.2 V
  growing to -150 mV at 19.9 V (~0.75 % low), peak 19.75 V, 20.0 V gives 19.66 V (fold onto its fixed-20 V level).
- **Sweep live view: the Running view of a deep sweep shows the swept range** (2026-11-10, operator finding on 7a1a5ed,
  CUKTECH C1 PPS sweep; fixed in 4e04668, hardware check pending). The badge names the range ("PPS 3.3-21V",
  "AVS 9-20V"), the gauge shows the range as dotted lines with a setpoint marker that moves point by point (plus the
  needle), and one line reads the last point ("req 12.30V  got 12.15V  err-150mV", caution colour when the point is
  outside the sweep's tolerance). Other rows render as before. Validate: host tests (`test_ui_sweep_live`,
  `test_sweep`, `test_kit`, `test_step_label`), `make gate` (stack stage); on hardware a PPS sweep on the C1 shows the
  marker walking along the band, the line following the points, and no flicker in the grid below.
  Follow-up (operator finding on hardware, fixed in 5e44447, hardware check pending): the grid's Sweep row listed one
  badge per volt with a dot that never moved; it is now one range chip ("3.3-21V", current underneath) like the PPS
  row above it, on the Running, Results and Steps views. Validate: `test_result_layout`, `test_ui_sweep_live`; on
  hardware the Sweep row shows one chip that goes green, amber or red when the sweep closes.
  Superseded (k2/pps-merge, built and host-tested only): the Sweep row is gone; the APDO's range chip and its sweep are ONE chip
  (worst verdict, small dim "S" mark), on Running and Results; the Steps view lists both. Hardware check pending.
  Superseded on Running (k2/running-view, 8e85d357): the sweep shows in the step graph (band following the setpoint, `Δ` error);
  the sweep hero and range gauge are gone.

## Not verified on hardware

- **Cable tab hints: one true action per state** (2026-12-08, `k2/emk-copy`; host tests `test_ui_connection` 765/765, `test_ui_connection_page`, `test_ui_pages` 4,004/4,004, `test_ui_no_truncation` 2,142/2,142, `test_ui_labels`, `test_ui_capture`; renders `runs/emk-copy/png`). The Cable tab said both "Unplug the charger to read" (charger waiting on the cable) and "Try with charger attached" (silent chip). Now: a charger waiting on the cable reads "Not read / Actions: Read e-marker" (the VCONN read runs with it plugged in); a chip silent alone "Wiggle, or use a charger"; silent with VBUS up "Actions: Read e-marker" (the attached read and its CC cycle); a listen-only read that heard nothing toasts "Replug charger to read" (Caution) instead of "Failed to read". User 2026-12-08: silent beside a charger waiting on the cable (VBUS dark) reads "Actions: Reset & re-read" (the wake's Rd, the charger asks at attach); inline reads "Replug charger to read" (was "A device may be in use"): the manual inline Reset & re-read Hard Reset is not proven to make chargers re-ask SOP' (Xiaomi 55 W bank sent none after a Hard Reset, ROADMAP 2026-11-28; PD Spec's re-attach + Hard Reset saw none, 2026-12-08), and it is refused on a bus-powered K2. Validate: Baseus 140W + e-marked cable, charger dark (K2 passive): Cable place hint, Read e-marker reads it; cable alone in the worn port, BACK during the retry: "Wiggle, or use a charger"; inline listen with no replug: the replug toast.

- **PD Spec START re-attaches a charger already attached to present the cable** (2026-12-08, `k2/pdspec-reattach`; host tests `test_ui_pdspec_session` 712/712, `test_ui_pdspec_tool`, `test_pdspec_engine`, `test_ui_no_truncation`, pytest `test_pd_spec`, `test_k2_remote`, node `test_k2tools`, ARM build; image +484 B, bss 0; **not verified on hardware**). Cause (inferred: no device log of that run, only `runs/baseus-140w-1207/run4/pdspec_result.txt`; Baseus 140W + Anker 240W, 1.4.2-31/37): after `pd attach` the contract is not the K2's own hold, so the Ra mode refuses ("contract") and the run went on with "cable: refused (3 A, 20 V)", 16 checks skipped. Now a warm START whose Ra is refused for a contract or a busy re-read detaches the charger (`fusb302::cc_detach`: Rd off, path open), arms the Ra and the spoof, and attaches it fresh through the existing warm wait; toast `Re-attaching to show cable` and status flags bit3 on every warm re-attach (the Ra's own detach too) (`k2_remote pd-spec status`: "re-attached the charger to present the cable", `--json` `reattach`). A cable that still cannot be presented refuses START (`cable not presented`, toast `Spoof not shown[: reason]`, status bits4-6 = reason, `cable_refusal`), and a charger the K2 detached gets its plain attach back after the gap. Any run that still starts without its picked cable (self-powered K2, a cold START's refused Ra) shows the `Spoof not shown` toast and the reason bits; a warm wait whose charger never asked the cable toasts `Cable not asked. Run as Off`. Cold START, Off and 3A unchanged. Validate: Baseus 140W + an EPR cable on the top plug, `k2_remote pd attach`, then `pd-spec start --confirm` (cable epr): log `[PDSPEC] warm start: contract, K2 detaches to present the cable`, `[EMKRA] on`, the charger back with EPR offered, result "cable: EPR 50V 5A", status reattach true; on the K2 page START the same toast; at the gap's end the attach scan runs (`cc_detach`'s 1500 ms Rd hold ends with the gap). If the log shows no `[EMKRA] refused: contract` before `cable not presented`, the run took the self-powered branch (`bus_powered`) instead: report it.
- **Store files read past an erased block; flasher wipes the volume over the original firmware** (2026-12-08, `k2/card-bad-record`; host tests `test_packstore` 505/505, `test_report_card_store` 25,538/25,538, `test_flasher_wipe` 7/7, ARM build; flash +1904 B, bss 0, static stack main loop 7480 B, packstore paths 7152 B; **not verified on hardware**). Cause (K2 2026-12-07, card 1 NotFound after a Deep run on 1.4.2-21, fs check "1 bad"): the restore-native round trip rewrote 0x080E0000 up while our littlefs superblock (block 0/1) stayed, so the live `/rc/00.pk` pointed at a block that read 0xFF; the reader stopped at the first header, the library read empty, and the run's card and sidecar were appended behind 571 bytes of 0xFF (full DFU dump `runs/card-bad-record/full/`). Store: the walk skips a run of 0xFF and reads on; records past a skip are recovered ones (a copy read without a skip wins, then the later in its file, then the lowest file); a rewrite keeps good records only and marks recovered ones (src 0xFE); `scrub()` rewrites damaged files without the losing copies; fs check counts runs and marks until then. Flasher: `flash` of our firmware over a committed app without the K2FW record (the original firmware) erases 0x080CB000..0x080F7800 first (ring, kept page, bootloader untouched) and checks blocks 0/1 read erased; the app formats it. Validate: flash this build over the K2 as it is (no wipe: 1.4.2-21 is ours) -> `cards list` shows card 1 with steps, provenance (op 8 part 0) and its PD Spec section; `fs check` 1 bad -> `fs scrub` -> 0 bad, card 1 still there after a reboot; next round trip: `flash` prints the wipe line and the K2 boots onto a formatted volume.
- **No silent ignores in k2_remote, the flasher and the dashboard** (2026-12-08, `k2/card-bad-record` 6954e5bc, 7c668340, 965c7ba1 + follow-up; host tests `test_k2_remote*` 549 OK, `test_flasher_*` 89 OK, node 556 + browser 77 OK; **not verified on hardware**). k2_remote: a K2 in DFU exits 3 naming the command not run (also on the forced vendor pipe); a timeout is "NOT confirmed" (exit 4); `factory-wipe`, `dfu`, `reboot` are confirmed by the USB enumeration (exit 7 when the K2 never left the app or came back as the wrong mode); a failed `fs scrub` repack exits 6. Flasher: flashing the original firmware, `--restore-native` and `restore-native` print a WARNING that its area overlaps our file system and our next flash wipes it; the wipe is a WARNING line; a kept volume (a WARNING when the installed app is uncommitted), `--any-backup`, `--no-reboot` and a refused native restore say why; `flash ORIGINAL --restore-native` and `restore-native` read whether our littlefs superblock is still at 0x080CB000 and then erase 0x080CB000..0x080E0000 themselves before the native restore (WARNING line; the restore rewrites the rest; a failed erase stops with an error before any native sector is written), so the round trip no longer depends on a prior factory-wipe; `reboot`, `restore-native` and `flash` confirm the K2 left the bootloader by its USB strings (`reboot` exits 7 otherwise; on 2026-12-07 `k2_flasher.py reboot` printed "Device rebooted." while the K2 stayed in DFU, and the following `factory-wipe` exit 3 was dropped by the calling script). Dashboard: a failed action shows in the banner until the next user action or its next success; a failed background read is logged once; card reads return absent only on a K2 refusal (a timeout or DFU shows "could not be read"); history store and `/api/ping` failures are shown/logged. Firmware audit, no change: unknown op and bad length are answered (UnknownCmd / BadLength); a queue overflow is logged `[RMT] request queue overflow`; frames with a bad magic or shorter than a header are not ours and get no reply (the tool then reports "NOT confirmed"). Validate: `k2_remote.py factory-wipe --confirm` prints "confirmed: the K2 is the bootloader"; `k2_remote.py reboot` prints "confirmed: the K2 is the app"; `k2_flasher.py reboot` prints "Confirmed: the K2 left the bootloader"; a command with the K2 in DFU exits 3; dashboard on a K2 in DFU shows the DFU banner.
- **Chargers page `/chargers/`** (2026-12-07, `k2/charger-site` df8533d2, multi-list files in the follow-up commit; node `test_chargerspage` 6/6, `test_charger_export` 14/14, headless Chrome at 1280 / 420 px; **no real export yet**). `docs/charger-tests/<slug>/charger.json` is the only data: one entry per exported PDO list (card, steps, Deep block, sibling list sidecars, that list's PD Spec run when its fingerprint matches, export date). `tools/charger_export.py <card no>` replaces its list's entry or adds one and refuses another charger's file (`--force` starts over); `make site` stages the files (`tools/charger_index.py`). The index has one row per charger (best offer over the lists, tallies summed); `?c=<slug>` stacks every list's offers, charger test and PD Spec run with `K2Report`; firmware and cable seen come from the export (`k2/card-provenance`; the PD Spec part falls back to `card.pd_spec`), else "unknown". The old .txt dumps are deleted: every charger is to be re-run and exported. Validate: export two lists of one charger from a K2 after a Deep run + PD Spec, `make site`, open `/chargers/`.
  - **Review fixes** (2026-12-08, `k2/site-review`, first real export: Baseus 140W, now `tests/fixtures/chargers/baseus-140w`; not verified on hardware). The index and the card head count steps as the K2's Results header does (pass / caution / fail / skip; Light-run listed and never-offered rows apart: Baseus 47 / 0 / 12), labelled "steps"; PD Spec counts checks, notes shown. Before, they counted card groups (4 / 0 / 5): neither the Results header nor the Cards note ("Test n/m pass": groups plus ranges). History summaries and the card compare name their unit (steps / groups / checks). Offers fall back to the steps' raw words when the list sidecar is gone; the card fingerprint (over the SPR Source_Caps) proves the SPR part whole and the padding slot before EPR, else the missing PDOs are named and caps rules not judged. Index columns sized and wrapped (no clipped cell at 1280 / 1024 / 420); the list's card no longer repeats the charger name.
  - **Publish without Python** (2026-12-07, `k2/charger-publish` 8f211405..97d691f6; node `test_chargerfile` 9/9 incl. parity with the Python tool's frozen outputs, `test_charger_submission` 9/9, headless Chrome `test_publishpage` 2/2; **not run on GitHub yet**). One JS module `tools/web/chargerfile.js` (read / merge / validate / slug). Dashboard Charger library PUBLISH saves `<slug>-card<no>.json` and opens the prefilled "Add charger" issue (`.github/ISSUE_TEMPLATE/add-charger.yml`); `.github/workflows/charger-submission.yml` previews on open/edit and, on a triage+ `approved` label, merges the file whose sha256 the last bot preview named into main, closes the issue and dispatches `pages.yml`. Local: `node tools/charger_export.mjs <saved.json>`. Decided 2026-12-07: `charger_export.py` stays for hosts/agents with a K2 on USB, pinned to the JS by `tests/charger_golden.py` + `test_charger_export` Golden; another charger of the same title goes to `<slug>-2`, `-3`... (workflow and node CLI; the preview names the folder). Validate: create the labels `charger-submission` + `approved`, let github-actions push to main, publish one card end to end.
  - **Charger metadata** (2026-12-08, `k2/site-review`; not verified on GitHub). What the K2 cannot know: the "Add charger" form asks Brand, Model name, Port tested, Other ports loaded (+ which) as required, Model number, version, Cable used, Link, Label photo, Notes as optional. Files gain `meta` {brand, model, model_no, version, link, photo} and per-list `meta` {port, other_ports, other_ports_what, cable_used, notes}; `chargerfile.js` / `charger_export.py` check them with one rule set (golden-pinned). The workflow parses the form, binds fields + photo into the preview sha256, stores `label.<ext>` (PNG / JPEG / WebP by bytes, 2 MB). A new charger's folder comes from brand + model; a charger already published (same fingerprint, any folder) keeps its folder; a rename is a manual `git mv` that breaks old `?c=` links (user, 2026-12-08). The Baseus moved to `baseus-enerfill-fh22-2c1a-140w` before its first push. The page titles Brand Model with the model number, link and label thumbnail; each list shows its port, cable and notes; old files say "Name from the K2". `charger_export.py` / `.mjs` take the same fields as flags (`--no-k2` edits an existing file). Also fixed: the validator refused real cards ("QC3+" group, "28V" EPR level keys), so the Baseus export could not pass the workflow. To verify: open an issue from the form on GitHub with a photo; the user-attachments image download is untested against GitHub.
- **Card provenance: build and cable seen per card part** (2026-12-07, `k2/card-provenance` e8abf705, ef1dae51, 42cde9c8; host tests only, **not verified on hardware**). A charger-test save records the build (1.4.2-<iteration>-<hash>) and the cable the charger saw (spoof that answered, real e-marker, "no e-marker" when a spoof was asked and stayed silent, else not read) in a 30 B record on the list sidecar (v3); a PD Spec save puts its own copy in the section wire (v4). CARDS op 8 reads either part; `cards export`/`show` gain `fw`, `cable_seen` and `pd_spec` {fw, cable_seen} (the old build hash moves to `fw_hash`); k2proto `decodeProv`/`cardsProv`. The opened card ends with Firmware and Cable NOTES rows. Without a spoof the K2 hears no SOP' request, so "asked, no cable" reads not-read there. Validate on a K2: run a charger test with a spoof armed, with a real e-marked cable and with none; `k2_remote.py --json cards export` shows each kind and the flashed version; the card's Firmware/Cable rows match; a PD Spec run on the same card carries its own pair.
- **PDO list kept for a charger with no stable id** (2026-12-08, `k2/sidecar-list` 6728cad9, 8853d820, 5c2183ee; host tests `test_report_card_store` 25,602/25,602, `test_charger_export` 16/16, `test_k2_remote_cards` 15/15, `test_chargerfile` 11/11, ARM build text +84 B, bss 0, main loop static stack 7480 B; **not verified on hardware**). Cause: the list sidecar was staged only with a stable id; Baseus 140W (VID 0x2717, PID 0, no XID) has none, so its saves got a provenance-only sidecar (44 B, n = 0) and op 6 / `/chargers/` showed no list. Now the sidecar holds the list with sid 0 (untagged, its own lead); a re-run replaces it, a run with no list keeps it; a sid-0 run never untags a tagged card; removing a card drops its sidecar (sid-0 ones were left behind before); a PD Spec save keeps the charger test's list. The list was never stored for this charger: `stable_id` is unchanged since 76bb1c05, PID 0 + no XID always gave 0. Export tools treat sid 0 as no charger id. Validate: re-run the Baseus 140W (Light is enough), `k2_remote --json cards list` shows `list` with 9 PDOs and sid 0 on card 1; export it.
- **`delay_us()`/`delay_ms()` in real time** (2026-12-07, `bf8227e6` + `c1e91904`, `k2/delay-real`, host tests only): both wait on the DWT cycle counter (`240 / AHB div` cycles per us, enabled and checked in `systick::init()`, old nop loop only if the counter does not run) and are `K2_HOT`; they hold with interrupts masked and in the fault handler. `delay_ms()` keeps `usb::service()` + both hooks once per ms inside the total (absolute per-ms deadline; a pass that overran skips the ms it used, `ms_step()`). Was 2.7-5.3x long. Callers rescaled to today's real time: e-marker VCONN power-up `40 -> 100`, rescan CC open `150 -> 300` (two `Delay` ops) and settle `50 -> 150`, presence-probe ADC settle `kSettleMs(30) -> 80`, wake-sniff VCONN off `20 -> 50`, Hard Reset send `5 -> 15`, fault USB pump `80 x 1000 us -> 80 x 2500 us`, DFU flush `60 -> 150`, reboot `200 -> 500`, load settle `20 -> 50`, shell QC settle `50 -> 150`, `kCcMeasureUs 100 -> 250`. Unsourced settles get today's real time: FUSB302 MEAS_CC `2 -> 5 ms` (4 sites), MDAC `1 -> 3`, TX FIFO flush `2 -> 5`, chip reset `10 -> 25`, INA237 reset `10 -> 25`, ADC wake-up `5 -> 15 us`, ADC cal `20 -> 50 us`. Kept: LCD `15/120/120/20/5` (ST7789 minimums), `legacy_only` `300`, USB detach `150/300`, boot `50/20`, every `millis()`/`micros()`-timed loop; the identity answer window stays `40 x (2 ms + read) >= 80 ms`. Image text `+248 B`, bss `+4 B`, hot block `+200 B` (13900 B headroom). `world_sim` `delay_us_factor` `2.79 -> 1.0`. Validate: boot time (bootinfo), LCD init on a cold boot, e-marker standalone / attached / wake-sniff reads, rescan and `legacy_only` on the Baseus 140W, a charger test, HID reconnect after reboot and DFU.
- **Self-powered attached e-marker `AlertBand` reboot warning** (2026-12-07, `k2/emk-reboot-alert` 1e456155; host tests `test_rescan_bridge` 77/77, `test_ui_connection_page` 319,475/319,475, `test_ui_capture` 1,563/1,563, `test_ui_no_truncation` 2,142/2,142, `test_ui_pages` 4,004/4,004, `test_ui_labels` 5,165/5,165, `test_ui_perf` 226/226 + ARM build, **not verified on hardware**): a VCONN miss of Read e-marker on a self-powered K2 (`pin_rd() != 0 && !usb::configured()`, `rescanbridge::emk_ask_first`) records the miss, then shows the amber `REBOOT CHARGER` alert on Connection > Cable ("No answer from the cable / OK reboots the charger, / the screen goes dark. / Then hold + until the / Cable page is back.", strip Back / Go); OK runs `rescan::emarker_cycle()` (refused: caution toast `Reboot refused. Read again`), BACK toasts `Cancelled`. Host-powered reads still cycle at once. +784 B `.text`, +8 B `.bss`; renders `runs/emk-reboot-alert/png`. Merged into `k2/integ` (gate-quick 9/9, flashed 1.4.1-16-e0d5122c, 2026-12-07): the host-powered half is verified on hardware (K2 on HID, Baseus 140W + `CONVPOWER` 240W): 6/6 attached reads cycled at once with no alert and decoded 50 V 5 A 240 W, 4/4 wake-sniff reads after reboots (490 ms each), two medium charger runs 41 pass / 0 fail / 12 skip, stack low 6816 B (`runs/emk-stab/e0d5122c/`). HW check owed (VBUS-only, Baseus 140W + e-marked cable): Read e-marker -> alert -> OK -> dark -> hold + -> Cable page with the cable read; the BACK path; a host-powered read still cycles without the alert.
- **E-marker UI fail clear/toast timing & Orientation-A `Rp/Rd` BMC bias** (2026-12-06, `k2/integ`; host tests `test_emk_attached` 50/50, `test_fusb302_scan` 6,270/6,270, `test_ui_connection_page` 319,422/319,422, `test_ui_pages` 4,004/4,004 + `make gate-quick` 9/9 passed, **not verified on hardware** for Orientation A `Ra`-on-CC2 or UI toast visual): (1) `held.hpp`/`.cpp`, `ui.cpp`, `ui_connection_page.cpp`: explicit `Read e-marker` failure in `ConnectionPage::read_failed()` clears stale held cable data (`held::clear_cable()`) and exits `Actions` to the Cable tab, while `Action::EmarkerScan` refreshes `ctx_.now` from post-scan `systick::millis()` (`done_ms`) so the `"Failed to read"` toast stays visible for the full 2 s. (2) `pd_phy.hpp`, `emk_attached.hpp`, `fusb302_cold.cpp`: Orientation A (`!is_attached`) biases `CC1` with `PU_EN1 | PDWN1` (`0x65`) and `HOST_CUR = 180 µA` (`~0.92 V`) during VCONN power-up and `SOP'` TX (`+64 B` `.text`, `+0 B` `.bss`, `68,492 B` image free). Flashed (`v1.4.1-4-4748ea77-dirty`, backup `runs/k2-backup-20261206T190616Z`); Canon cable in orientation 2 (`idle CC2 = 1644 mV`, no `Ra`) returned `no chip found`; awaiting Orientation A (`Ra` on `CC2`) hardware test.
- **Link menu PPS `Accepted` transition grace window** (2026-12-06, `k2/integ`; `test_ui_connection_page` 319,419 checks + `make gate-quick` 9/9 passed, **not verified on hardware**). Added `kReqGraceMs = 600` post-`Ready` transition grace window in `ConnectionPage` (`include/k2/ui/ui_pages.hpp`, `src/ui/ui_connection_page.cpp`) so rapid PPS/AVS step changes (`Request -> Accept -> PS_RDY`) do not flicker `"Accepted"` / `"Requested"` in the Sink slice, info head, or State row; stalls `>= 600 ms` and `Reject` still surface immediately (+212 B `.text`, +16 B `.bss`, 69,108 B image free). HW check pending: verify with a live PPS ramp (e.g. Baseus 140W + Pixel 11 Pro) on the K2 Link page.
- **Shared column/rect streaming API + 2-bit AA 12x12 icons** (2026-12-06, `k2/integ`; host tests and `make gate-quick` 9/9 passed, **not verified on hardware**). Added `gfx_stream_col()` and `gfx_clip_rect()` (`K2_HOT`, `include/k2/ui/gfx.hpp` / `src/ui/gfx.cpp`) shared by `RipplePage::draw_col()` and `GraphsPage::paint_col()` for single-burst clipped column streaming without per-run `fill_rect` overhead. Upgraded all 25 custom `12x12` icons (`docs/ui_mockups/render_mockups.py`, `tools/gen_icons.py`, `src/ui/ui_icons.cpp`, `include/k2/ui/ui_icons.hpp`) from 1-bit `uint16_t` masks to 2-bit 4-level anti-aliased `uint32_t` masks (`icon_palette()`, `icon_alpha_row()`, `icon_alpha()`), updating `draw_icon()`, `Elem::icon()`, `paint_link_icon()`, and `link_hit()` (+896 B `.text`, +0 B `.bss`, 69,316 B image free). HW check pending: flash and verify ripple/graphs column streaming smoothness and reworked AA icons (especially `Bolt` in Trigger/PD compat, `Check`, `Socket`, `Glass`/`Sand` PC-link indicator) on the K2 LCD.
- **Charger test settings page** (2026-12-05, `k2/ct-settings`, lab `runs/ui-ct-settings`; host tests and ARM build only,
  **not verified on hardware**). Test level, Sweep step (was Sweep resolution; k2_remote and web labels too, key `sweep_resolution` kept), Huawei/Samsung and Wake port leave the K2 list
  for one page (`CtSettingsPage`, masthead CT SETUP, remote page `ctsettings`): K2 page > Charger test, and the charger
  test's Tests > Settings (after Custom... / Last results); Back returns to the opener. Four one-line rows over the kit help
  window (`kit::paint_help`, UI_SYSTEM 5.19 / 7.10a) that explains the focused row's shown value. Renders
  `runs/ct-settings/png`. HW check: K2 > Charger test opens the page, Back lands on the row; Tests > Settings opens it, change
  Test level to Deep, Back: the preset counts and Review's Depth follow (the Tests Depth row is gone); help follows cursor and editor value in all four rotations; Wake port toggles the
  idle Rd (`k2_remote` state); `k2_remote page ctsettings` opens it over the K2 page.
  **Verified on hardware 2026-12-05** (1.3.0-1165-c83d9e65, ZIMI 50W, `runs/hw-1205b/`, `runs/hw-1205c/`): K2 > Charger test and Tests > Settings open CT SETUP, Back returns to the Tests Settings row; help follows the cursor in all 4 rotations (Phone sweep text 4 lines); Wake port On kept the ZIMI at 5.06 V for 50 s after `pd release` (Off drops it at 30 s). Home PD box reads 20V2A on the ZIMI.
- **Home PD CHG/SNK box: highest-voltage offer with its own current** (2026-12-05, `k2/ct-settings`; host only, **not verified
  on hardware**). The charger line read max V and max A from different offers ("20V3A" on a ZIMI whose 20V offer is 2A); now
  `hm::top_offer` shows the top offer (a fixed one on a tie, an APDO only when higher; EPR counts): ZIMI "20V2A". HW check: the
  ZIMI on the top port, Home box PD reads 20V2A.
- **Selftest pd_codec / pd_sink / sweep_sum slower on 1.3.0-1120** (2026-12-05, `k2/perf-regress`; static only). The
  K2_SELFTEST=1 hot block ends 4 KB short of 0x08040000 (was 36 KB at 97820ce5), so unpinned callees fell past the window:
  make_caps, pd::apple_model/vendor_find (pd_codec), report_card Out::u/ch/str (sweep_sum, since size-ct 63f02103),
  std::__equal<uchar> (pd_sink). Now K2_HOT / link.ld pins. zw only checks the check and its touch() targets. pd_sink also
  runs new code (plan_request's source_offers_epr, decode_rdo 61 -> 75 insns): its delta is only partly explained.
  HW check: `make perf-check` on a K2_SELFTEST=1 image.
- **Link charger hero = top mode** (2026-12-05, `k2/ux-1205`, host tests only, **not verified on hardware**): the Link Charger slice and the Charger page header (K2 and web) read the largest offer of the live list (EPR merged when present, SPR only when cable-limited), never the SCEDB PDP; cards keep the PDP. HW check: ZIMI 50W reads 45W; with the 5 A spoof unlocking PPS 5 A, 55W.
  **Verified on hardware 2026-12-05** (1.3.0-1159-b03cb6cd, ZIMI 50W): Link Charger slice and Charger header read 45W; Charger library masthead CHG LIB; `k2_remote screenshot` works with the setting gone.
- **UX walk 2026-12-05 fixes** (`k2/ux-1205`, 1.3.0-1129 walk; host tests and ARM build only, **not verified on hardware**). Cable place lost the borrowed Sink library row (K2_LOOPPROBE=0 fell through to the Device list, 6cafa909); Sink library list and detail share one colour rule, a device-limited twin (a 5V 3A device on a 65 W charger, Higher Capability included) is green (`present::rating`, fb24ac40, ecc341e2); K2 page notes on Wake port (66d8e607) and Huawei/Samsung (d1f166e7); the value editor box no longer overlaps the row note in landscape (f94f7e48); PD Spec Running drops the "In item" timer (3ea251ae); "Charger results" is "Charger library", next to Sink library in Tools (3d704efa). HW check: Link > Cable actions show Read e-marker, Save cable, Library (opens Saved cables), Spoof as...; ~~K2 page Test level OK at Medium in a landscape rotation: box edge whole above the note; Wake port / Huawei/Samsung notes~~ (superseded: those rows moved to the charger test settings page, `k2/ct-settings`); Tools order Black Box, Charger library, Sink library; a 5V-only device twin on a 65 W charger has a green bolt.
- **page diag opens the FUSB302 row** (2026-12-05, `k2/hw-1205-fixes` 9b0997d6; host tests, text +0 B). `Menu::Diag` alias focuses K2 page System > FUSB302 (`SettingsPage::kDiagRow`), was USB link. HW check: `k2_remote page diag`, FUSB302 row focused.
- **Module state structs, second set: 8 modules** (2026-12-05, `k2/state-structs2` from `k2/integ` bff50223; full `make -j6 K2_WERROR=1
  test`, ARM `docker-build K2_WERROR=1`, K2_LAB=1 and K2_SELFTEST=1 link; not run on a K2). diag_live, survey, dpdm, load, shell_hw,
  dbg_hw, bootinfo, systick move to one constinit `g_st`. text -392 B, .data -4 B, bss +20 B, hot headroom +152 B; static stack and ISR
  sum unchanged. Measured and dropped (text grew or flat): fctrig, held, i2c. Member order matters: small fields first, the most-called
  object at offset 0. HW check: perf-check on a selftest image (systick micros/ticks now inline sample()), a PD soak, a UFCS/QC trigger.
- **One Trigger tool: PD offers and FC modes in one list** (2026-12-05, `k2/ui-trigger` 9b253950 + d073d1cc from `k2/integ`
  68c65c08; full `make -j6 K2_WERROR=1 test` passes, ARM `docker-build K2_WERROR=1` ok, **not verified on hardware**). text 746536 ->
  743472 B (-3064 B), bss 0. Lab `runs/ui-merge/lab.html`; user decisions 2026-12-05: Scan heads the FC rows after the PD/PPS/AVS offers (2 px divider);
  one Value, Confirm and Live screen for both sides; FC Live reads Offer / Asked / Got / Resets `n/a` (the 10 s VBUS trace is gone); a fifth Live row, State, reads
  Requesting / Ready / Holding / Released plain and Rejected / Hard reset in kError (coordinator 2026-12-05, no toast).
  Stop before retreat, the scan grid and the release monitor are unchanged. `Menu::PdTrigger` stays an alias (`k2_remote page
  pdtrigger`, the web); tool slot 1 retired; rail `TRIGGER`. Renders `runs/ui-trigger/sheet.png`. HW check: Tools > Trigger with a PD
  charger lists the offers, the divider, Scan, then the FC modes; a PD row: Value (V, then A for PPS/AVS), Confirm (two OK), Live with
  Back = Stop releasing to 5V, a second Back to the list; an FC row (QC3 charger): Value, Confirm, Live (Asked/Got), Back = Stop; Scan
  shows the grid; a load on the other port blocks the rows (note); `k2_remote page trigger` and `page pdtrigger` both open it; all 4
  rotations; heartbeat `stack_free`.
- **fusb302 driver state in one struct (size lever 5)** (2026-12-05, `k2/fusb302-state` 518dbea8..100b73ef from `k2/integ` 6e887278;
- **Module state structs, 16 modules** (2026-12-05, `k2/state-structs` b9b97d16..532bc05e from `k2/integ` 7ea84ca6; full `make -j6
  K2_WERROR=1 test`, ARM `docker-build K2_WERROR=1`, K2_SELFTEST=1 links; not run on a K2). Each module's zero-initialised globals sit in
  one constinit `ModuleState g_st` (.bss): dpsniff, lcd, emk_spoof, power, svooc_trig, transcap, idle_hw, rdcomeback, boottrace,
  fastcharge, usb, mainloop, pdtrace, adc, uart2, twin_hw. text -1788 B, bss +64 B, .data unchanged, hot headroom +940 B; static stack
  worst +8 B (7424), ISR sum +8 B (692: dpsniff isr_body frame 40 -> 48). No behaviour change intended. HW check: perf-check on a
  selftest image (LCD stream, dpsniff ISR), a PD soak with the Baseus 140W, a VOOC monitor / SuperVOOC trigger run, a transition capture. **HW 2026-12-05 partial** (1.3.0-1165-c83d9e65): PD soak passed (soak-1205a 4.0 h, soak-1205b 1.06 h, Baseus 140W, PSP low 6768 B); OnePlus 120W over USB-A to C, `--units vooc,svooc,svooc65`: 3 pass, VOOC detected (ident 0xA8), SVOOC ceiling 0x06D (10.9 A asked, 120 W claimed, vmax 11.01 V held, no load, 62/62 replies, 0 missed), OPPO auth unanswered, PSP 6768 B / MSP 1448 B free, no stalls (`runs/vooc-1205/ct2.log`, `stream2/`). The first plug orientation read D+/D- open and skipped all three (bottom port, as 11-30); flipped, all ran. perf-check on a K2_SELFTEST=1 image (1.3.0-1168-7628802b vs baseline 1.3.0-1125): 27 checks within tolerance (dpsniff/LCD paths flat, fc_proto -6.3 %); only the `ws_slow` slow-flash canary +6.5 % (136076 vs 127794 cyc): same code, address moved 0x080C07B0 -> 0x080C0FE4 (mod 16 0 -> 4). d23673f2 aligns `ws_slow_fn` to 16 (selftest only, shipping image unchanged): 127794 cyc again on 1.3.0-1172-d23673f2, perf-check passes. Full `make gate` passed on 7628802b (image free 70636 B, PSP 3416 B free after the worst path; runs/gate-1205-full3.txt). Inline VOOC monitor (1.3.0-1168, OnePlus 120W USB-A -> K2 -> OnePlus phone, ~20 s charge): session 1 handshake yes (ident 0xA8 reply 0x00D, 26 pairs), 790 frames / 395 pairs, 13 commands, 0x82 replies n=361 every 44.0 ms (0x044..0x07F), peak 8.81 V 3.61 A 31.8 W through the K2, PSP low 7264 B, MSP low 1404 B (dpsniff ISR), 0 stalls (`runs/vooc-inline-1205/stream/`). Transition capture (1.3.0-1168, Baseus 140W): manual `transcap arm` + `pd attach 9000` + `trigger`: frozen, 1920 samples over 2.25 s, 5 markers, 671 pre-trigger samples rolled out of the ring (lost = ring overwrite), max gap 28.3 ms (remote commands in flight); the soak-1205b automatic hold-start captures read lost 0, max gap 11-13 ms, as the pre-struct soaks (11-12 ms). All HW checks of this entry done.
- **Module state structs, follow-up** (2026-12-05, `k2/state-structs` 47604316..ebfad316 from `k2/integ` aed9f234; full `make -j6
  K2_WERROR=1 test`, ARM `docker-build K2_WERROR=1`, K2_SELFTEST=1 links; not run on a K2). Charger test session/card store state in
  g_st; non-zero-default globals folded encoded (zero = default): lcd divider (XOR) + DMA flag (inverted), usb log/HID switches
  (inverted), uart2 baud and idle_hw saved config (set before first read, so zero-initialised). text -108 B, .data -16 B, bss +20 B, hot
  headroom +56 B; static stack worst +8 B (7456: lcd flush_ping frame 16 -> 24), ISR sum 692 unchanged. Not kept: fctrig (+428 B text),
  emk_spoof Mi auth config (+68 B net), usb pull state (+28 B). HW check: LCD paint and DMA, USB log on/off, a UFCS trigger, idle dim/off
  and a brightness save.
- **fusb302 driver state in one struct (size lever 5)** (2026-12-05, `k2/fusb302-state` 518dbea8..3fbbc6e6 from `k2/integ` 6e887278;
  full `make -j6 K2_WERROR=1 test`, ARM `docker-build K2_WERROR=1`, K2_SELFTEST=1 links; not run on a K2). Every file-scope global of
  fusb302.cpp / fusb302_cold.cpp, the placement buffers and function statics included, is a member of one constinit `detail::g_st`
  (4292 B, .bss; the driver's only RAM symbol). text 751632 -> 749036 B (-2596 B), .data -40 B, bss +44 B, hot block -872 B, static stack
  worst 7416 B unchanged; service 2094 -> 1998 insns, frame -48 B.
  The -1 levels are stored inverted (`UnknownMv`); the physical cable has a valid flag. No behaviour change intended. HW check:
  `perf-check` on a selftest image (PD service/poll checks), then a PD soak with the Baseus 140W (attach, caps, requests, detach, re-read).
- **K2 page merge + kit value editor** (2026-12-05, `k2/ui-k2page` from `k2/integ` 6e887278, 77ed88ea 7cb1a2a2 a13ac16e; full
  `make -j6 K2_WERROR=1 test`, ARM `docker-build K2_WERROR=1`, not run on a K2). text 751632 -> 749160 B (-2472 B), bss 0. The
  Memory, Display, Autorotate, Home boxes and Diag sub-pages become rows of the K2 page (42 rows, headings Display / Home
  boxes / Memory / System); one kit value-editor row (OK boxes the value, -/+ apply live, OK or Back keeps it) for every
  multi-value setting; two-value settings stay OK toggles; Scrub storage is its own action row with a toast; long OK on a System
  row shares the newest log; Reset boxes arms then confirms. Old menu ids stay reserved and alias to their K2 row. UI_SYSTEM
  7.10. HW check: K2 page in all four rotations; edit Smoothing, Test level, Sweep resolution, Long Back, Brightness, Dim after,
  Screen off after, Box 1 and Autorotate (screen turns live, Back keeps it), reboot and see the values kept; Reset boxes arm,
  wait out, arm + confirm; Scrub toast; long OK on FUSB302 opens the log QR; `k2_remote.py menu` for Memory / Display /
  Autorotate / Home boxes / Diag lands on the K2 page; heartbeat `stack_free` after a walk.
- **Ring 9 -> 7 stops: Ripple and Lines become views** (2026-12-05, `k2/ui-views` 1fa6faad, b5152c58 from `k2/integ` 6e887278;
  merge lab `runs/ui-merge/lab.html` #graphs / #numbers, user Q4, Q5 A, Q6 B; host tests and ARM build, not run on a K2). Ring: Home,
  Numbers, Graph, Link, Tools, Log, K2. Entered, + shows the second view (Lines, Ripple), - the first (Readings, Trends); the strip
  names the other view (`Numbers` on - in Lines), OK keeps Zoom / Ripple settings, the masthead names the view, the rail follows it (Lines V / A / W), the stop keeps the last
  view. Readings drops CC1, CC2, D+, D- (6 receipt rows). Long Back stays stored in the nine-page numbering (an old Lines / Ripple
  target lands on Numbers / Graph); remote list 0..6, `k2_remote settings set long_back Lines|Ripple` aliases; `page lines` /
  `page ripple` open the merged stop on that view. A rotation no longer drops an entered Numbers / Lines to the ring. text +220 B,
  bss 0. Renders `runs/ui-views/png/contact_sheet.png`. HW check: (1) walk the ring with + / -: 7 stops, mastheads HOME,
  NUMBERS, GRAPHS, LINK, TOOLS, LOG, K2; (2) Numbers: OK, + -> LINES with `Numbers` on -, live CC/D+/D- bars; - back; Back ->
  ring shows LINES at the Numbers stop; (3) Graph: OK, OK cycles the zoom, + -> RIPPLE (rail V / A / W, `Trends` on -, OK opens
  the settings, long OK holds), - back with the zoom kept; (4) the K2 row Long Back offers 7 names in the value editor; a K2 whose stored target was
  Lines or Ripple boots onto Numbers / Graph; (5) turn the K2 on an entered Numbers / Lines: it stays entered; (6) all four rotations.
- **One kit text cell (size lever 1, second pilot)** (2026-12-04, `k2/ui-cells2` 70f06110 from `k2/integ` c097c089; full `make -j6
  test` passes, ARM `docker-build K2_WERROR=1` ok, not run on a K2). text -92 B, bss 0, hot headroom -244 B. `kit::text_cell` replaces the
  charger test's put_line body and PD Spec's / PD Stress's put_cell_raw; host renders byte-identical (1736 panels incl. PD Spec in four
  rotations). PD Stress (off by default) compiles on the host only, no render test. Validate on a real K2: charger test Waiting, Results
  and Resume cells, PD Spec Review and Running in portrait and landscape (right-aligned values on their edge, nothing left behind when a
  value shortens).
- **EPR charger cards take the EPR power** (2026-12-04, `k2/epr-pdp` from `k2/integ` 0fc8b579, see `git log k2/epr-pdp`; host tests and ARM
  `docker-build K2_WERROR=1` only, **not HW verified**; text +36 B, bss 0). The Baseus 140W was saved as "XIAOMI 100W N1": the card PDP
  came from the SCEDB SPR PDP (byte 23); its logs show `Source_Cap_Ext ... PDP=100W EPR=140W`. `pd::probe_result` now takes max(SCEDB PDP, SCEDB EPR PDP, largest EPR offer at positions 8+);
  no SCEDB: the largest offer as before; an SPR-only charger reads as before. Cards match by list (fp / sid), not PDP, so the old card
  is kept; a repeat now takes the run's PDP (`fold_repeat`), an auto name follows the watts, a user name stays. HW check: Baseus 140W on
  the top plug, quick PD test, card reads 140W and stays N1.
- **Small-families size pass** (2026-12-04, `k2/size-families` from 0fc8b579, c956541b..d2ef19cf; full `make -j6 K2_WERROR=1 test`,
  ARM `docker-build K2_WERROR=1`, not run on a K2). text 801832 -> 799484 B (-2348 B), .bss 0, static stack worst 7696 -> 7672 B:
  noinline on 23 callees LTO copied at 3+ sites (packstore::Store and PageBase ctors, SmallField::init, ...) -920; K2LOG passes
  id | sig << 10 as one word (`log_packed16`; ids >= 1024 or > 11 args keep `log_packed`) -1264, wire and logdb unchanged;
  charger-test view flags in one loop -160. Renders identical (1085 panels, 6 dump tests). Tried, dropped: encoder tables for
  hunt/ripple/SVOOC rows/CT u16 runs -4 (goldens identical), zeroing the page-arena slot +68. HW check: `k2_remote.py log` /
  `tools/logdb.py` decode a no-argument line, a `%s` line and a 12+-argument line ([HUNT] step, [BB] saves) as before; the Share
  log (binary ring) reads the same lines; `charger-test view` flags match the screen (Review, Waiting, resume); boot and littlefs
  stores load; menu pages open.
- **Link page without input signatures (size lever 1 pilot)** (2026-12-04, `k2/ui-cells` 94b83b49 + 95ba711b from `k2/integ`
  0fc8b579; full `make -j6 test` passes, ARM `docker-build K2_WERROR=1` ok, not run on a K2). text 801832 -> 799108 B (-2724), bss +24 B
  (page arena: the debounced USB link). The Link page drops its input hashes (CheapSig, BodySig, EmptySig, dev_sig, survey_sig, eight
  mix_* helpers) and builds its cells every 10 Hz page tick; the painters' own output hashes decide what repaints. The USB link, the
  no-PD fc and draw current keep their Row D debounce. Host renders byte-identical (1664 panels incl. the Device place in four
  rotations); steady-link and no-PD jitter content pixels 0 as before. match_live and the row builders now run every tick (host -O0:
  about 41k extra instructions per tick; the Link code sits in the zero-wait window, hot headroom +2168 B). Static stack worst path
  7696 -> 7448 B. Validate on a real K2: Link Overview, Charger, Cable and Device places with a PD charger under traffic (a sweep or a
  renegotiation storm) and a no-PD charger with a load: no flicker, values update, heartbeat `stack_free`, and the main-loop pass time
  on Link against another page (`[UI]` timings): the extra per-tick build must not show.
- **Shell words on the host, CDC parser behind K2_LAB** (2026-12-04, `k2/shell-host` from 0fc8b579, 36ad5c42 a5d5c08e 862b88ee 7dad00ee 17cc8326 58ee3f5b; full
  `make -j6 test` passes, ARM `docker-build K2_WERROR=1` ok for the default and K2_LAB=1; not run on a K2). text 801832 -> 777856
  (-23976 B), bss -168 B. New remote 0x2C CDC_STREAM (stream start/stop, log tap); PD_TRIGGER_STATUS carries the contract; twin
  status/inline/learn replies grow. `k2sh` `!line` / `sh line` print the old text from remote replies (`tools/k2sh_words.py`,
  golden `tests/fixtures/shell_words.json`: 184 parse lines, 56 word scenarios); lab words need K2_LAB=1. Differences: `state` V is
  the latest sample, not the 2.5 s mean; twin run/inline refusals read "busy"; fc above 5 V and twin run arm the lease over HID (k2sh keeps it; exit cancels its twin run and stops). Web Terminal unchanged (it
  never used the CDC shell).
  k2_stream/pd_trace start over HID: start them before `ct_start.py` takes the lock. K2_SELFTEST=1 builds the parser only since `k2/shell-host2` (eebb4c22): FLASH fits (9764 B free; integ f590fb57
  was 3032 B over), the hot block still overflows the zero-wait window by 1204 B (376 B with K2_PDSPEC=0 K2_WEBUSB=0); hard-gate
  builds a K2_LAB=1 variant (e443ed81).
  Static stack worst path 7704 B (+8: the LTO frame of `Ui::identify`, a UI path; K2_LAB=1 7696 B), PSP +168 B from .bss.
  **HW check:** flash the default build; `k2sh`: `sh state`, `sh diag`, `sh mem`, `sh fc trigger qc2 9000 confirm` (lease armed, kept
  past 30 s), `exit` (stop, 5 V); `sh twin list`; `sh log on` (log lines on the port); `k2_stream.py record --seconds 10` and
  `pd_trace.py stream` (stats lines); `picocom /dev/ttyACM0` shows the log-port greeting and ignores typing; `sh accp read 0x80`
  prints the K2_LAB hint.
- **strlen-per-site pass** (2026-12-04, `k2/size-strlen` from e0e9addf, dda19c4a..1580d72c; full `make -j6 test` passes, host renders
  byte-identical (2413 dump files), ARM `docker-build K2_WERROR=1` ok; not run on a K2). text -2316 B, bss 0: -foptimize-strlen on cold
  objects (-124), C-string overloads of gfx_text, text_width, draw_verdict, Ident/Stack add, mix, unpack, speed_short, Cat::s and
  Link/twin helpers (-2192; strlen call sites 340 -> 243). A `{}` argument now picks the C-string form as nullptr:
  `strpack::sv_of` keeps it the empty view. Static stack worst path 7696 B. The K2_SELFTEST variant overflows FLASH by 7744 B
  (already overflowed before this pass); perf-check not run.
- **Dense Log and Black Box; a late capture keeps its Source_Capabilities** (2026-12-04, `k2/logbb-dense` 8fae884d + 53b4226a + 8295abdb from `k2/integ` 75902e54; host tests and ARM `docker-build K2_WERROR=1` only, **not HW verified**; text 811708 -> 811984 (+276 B: the 0-msg fix +300, the dense pages -132, 14 list rows +112), bss +272 B, image free 2684 -> 2408 B). One kit dense list (`RowList::init_dense`, UI_SYSTEM 5.4a: font 12, 16 px rows, 10 px marker, col2 column, one 15 px note line) for the Log place / PD diagnosis (33 px stamp, count column), the Black Box list (headings, one line per capture with `#id span` and age), timeline (14 px rows, time then `RX`/`TX` event) and Link; lists show up to 14 rows (`ListView::kMaxRows`). Lab deviations accepted (2026-12-04). 0-msg cause (proven on the host, inferred on the K2): a capture triggered late in a run of repeated Source_Capabilities missed the run's first frame (older than the 1536 B pre-window) and held only Polls, so it read "33s 0 msg", group "?"; the capture now leads with that frame and the run shows as `SrcCap xN` (`test_pdtrace_view`). Renders `runs/logbb-dense/contact.png`. Validate on a real K2: Log place in portrait and landscape (stamp, counts in one column, the focused note), Black Box list with a fresh capture (age tail, `REC` while filling), a timeline after a long SrcCap run (fingerprint group, not "?", `SrcCap xN` row, nonzero msg count), +/- walking the timeline, Link page; `pd_trace.py capture N --raw` shows the lead Rx frame first.
- **Charger-test size pass** (2026-12-04, `k2/size-ct` from 75902e54, 17fda662..0c4638ff; host tests and ARM `docker-build K2_WERROR=1`,
  not HW verified). Image free 2684 -> 4500 B (-1816 B, clean build at HEAD; .data, .bss and the hot block unchanged), no visible or behaviour change:
  one text writer (`text_out.hpp`) and bit reader (`bit_reader.hpp`) for card, delta, session, cautions, sweep, SVOOC and step labels
  -1208; legacy units planned without an empty caps constant -224; card plain fields through one table -88; state-change log table, unit
  names, Store/remote folds -166; journal timed tail -48; one `open_share` call -72. Renders identical (2407 panels, 15 UI dump tests),
  card wire format unchanged. Tried, no gain: `noinline` on six twice-inlined helpers (plan_pd_unit, pps_span, Journal::drop, ...) net 0;
  copy_fields direction merge -8; put_clip_n share 0. Not tried: attach/hold fold, explanation ladder table, opp_rail/labels tables.
- **Remote + shell size pass, no visible change** (2026-12-04, `k2/size-remote` from 75902e54, 954e3c8e..127046d5; host tests and ARM
  `docker-build K2_WERROR=1`, not HW verified). Image free 2684 -> 5292 B (-2608 B text, clean build b1c1a55b; .data, .bss, hot block unchanged).
  HID reply encoders write plain fields from 1-byte packed tables (`Writer::fields`, `kPack`), kept only where the ARM build
  measured a gain -1184 (954e3c8e, 15d4eb84); shell `same()` and lab `eq()` take the word as a C string (a string_view from a
  pointer costs a strlen per call site under -Oz) -792 / -88 (af514fd2, 50efa9da); lab Line keys/names as C strings -244
  (086e87c0); shell-access rules as 2-bit kinds + ops masks -212 (cf6324f4); lab option table as offsets -80 (127046d5). Proof:
  encoder goldens (every converted encoder, out sizes 0..58, random fills), a 1.28 M-line shell transcript and an exhaustive
  `shell_control` check (50 M cases), base vs new byte-identical; host renders (test_ui_mockup, test_ui_charger_test, 1189 dumps)
  identical. Lead: string_view-from-literal strlen is still ~3.3 KB image-wide
  (ui_connection_page, ui_pages, ui_twin, ui_home, ...). HW check: `k2_remote.py info/state/memory --json`, a shell session
  (`help`, `state`, `fc vooc`, `twin list`, a lab line with `--json`), the PC-link hourglass on a control request only.
- **Charger-test strlen pass** (2026-12-04, `k2/size-ct2` from 9a92fe40, 458113c5..ee1ad1b8; host tests, full `make test` and ARM
  `docker-build K2_WERROR=1`, not HW verified). -576 B flash (image free 4224 -> 4800), no visible change: `strpack::for_cstr` walks a C
  string with no string_view, so a literal no longer inlines a strlen per call; bootinfo and the card's `Out::str` use it (-302), result
  layout gets C-string `word`/`begin` overloads (-226), Waiting tags as views and `put_sentence` (-32). Renders identical (2413 panels).
  Tried, no gain: resume_text `sv` ternaries (+40), walk levels as views (+56), `put_clip` returning its view (+24), drive 8.3 names as
  `sv` (-4).
- **UI pages size pass** (2026-12-04, `k2/size-pages` from 75902e54, 1d81a230..012281af; host renders byte-identical (3489 dump
  files vs base), targeted host tests pass, ARM `docker-build K2_WERROR=1` ok; no visible or behaviour change; not run on a K2). text
  -2864 B, bss -88 (page arena 7200 -> 7120): shared kv_static/kv_below for Diag/Memory/Lines (-162), pick_list on small lists +
  dead TopBar state (-964), ConnectionPage::open_body + dead fields (-312), dead page icon state (-172), rail opp cells (-112),
  Graphs/Ripple resets (-160), Twin pick_list (-92), out-of-line Ui::content_viewport (-596), Cards head (-96), pg::draw_countdown
  (-244), Twin arm (-62), Home forget_cells (-42), kv_static label table (-8, keeps the static stack worst path at 7672 B).
  Removal cost per small page (own + inlined, strings/menu entries excluded): Trigger 5502, PdTrigger 5576, Lines 3858, Ripple 3834,
  Detail 4004, Graphs 5368, Diag 1420, Memory 810, Display 1022, Autorotate 368, HomeBoxes 664, UsbLink 674, QrTest 628,
  CableR 2618, Share 2014, Battery 5244 B. Follow-ups: same busy gate in four fusb302_cold request_* (~140 B); countdown copies in
  loop_probe/pdstress/charger_test could use pg::draw_countdown (~60 B each); dead icon_/bar_valid_ writes in ui_diagnosis/
  ui_pdstress_page; test_spec_rows does not build without K2_SPECROWS.
- **Compat size pass + gate image-free floor** (2026-12-04, `k2/compat-trim` from b74a2a08, a88d5db6..c559a936; host tests and ARM
  `docker-build K2_WERROR=1`, not HW verified). Image free 864 -> 2068 B (-1204 B text; .data, .bss and the hot block unchanged), measured
  per step: Setup slices one builder + one saved-item reader + Request-only twins through the sink rules + small folds -800
  (a88d5db6, 2e5a406c); Result built in place, zero-valued Unused verdict, shared `kit::kSlices` with Link -288 (769f4a3c, 272482c9);
  duplicate `put_level` copies (Compat, Twin), select_picked, one list path -116 (c77b54e8, c559a936). Renders identical pixel for pixel
  (Compat 143 dumps in 4 rotations; Link 247, mockups 203, Twin 10). A Request-only twin's 0 A source PDO now reads Unused (was Ok).
  Gate step 11 prints `image free N B`, warns under 4096 B, fails under 512 B. Not done: out-of-line `round::mw_to_w` (~8 B per copy, a
  call costs about as much); an emlib `find()` for `lib_find_current` (net 0 B). User-approved visible cuts (2026-12-04): no NoCaps
  screen, Setup stays at SOURCE (-392, 9f91c7fc); no Result row notes (-188, 3eb646bc); Source/Sink slices name only (-152): image free
  2800 B. Moving gate baseline (20826dc8): last passing gate per branch + HEAD~1 snapshot, WARN > 1024 B text per change. HW check:
  Compat Setup/Pick/Result, a no-PD-list charger lands on Setup at SOURCE; `compat` from Library pages; heartbeat stack_free.
- **Held offers survive a charger test's closing re-attach** (2026-12-04, `k2/link-epr6` 53ecbdee; +40 B text). The run's last unit attach cleared the held list (`held::attach_edge`); with Wake port Off the charger stayed dark and PD Trigger read "no PD". An attach edge within 2 s of a running test, same driver session, now keeps the offers. HW: two first-after-boot Light runs read ready, PD Trigger woke the charger and took 9V (`runs/link-epr6/hw/`). Not HW-checked: a real replug within 2 s of a run end still drops the list (host test only).
- **PD Trigger opens on held offers** (2026-12-04, `k2/link-epr4` bee6ce06; host tests, gate-quick; +164 B text, bss +0). Tools PD Trigger is ready on valid `held::shown_caps()` alone (a dark charger after a run too: cold != missing); the page wakes the charger (`Ui::wake_source`) and opens the wizard when live caps arrive. PD Stress keeps the live-caps rule. HW on 891 (Baseus): live path after Light and PD-only Medium runs lists the offers and requests 9V (`runs/link-epr4/hw/`); the held path (5 V, no contract) did not recur, so it is host-only. Validate: after a run that leaves 5 V with no contract, Tools PD Trigger reads ready, OK lists the offers within ~3 s.

- **Kind badges narrowed to the visual areas; blue FC badge; Spoof page one filled square** (2026-12-04, `k2/badge-scope` from 8bd5ad57; host tests and ARM `docker-build K2_WERROR=1` only, **not HW verified**; vs 3999467e text 812728 -> 812952 (+224 B: removals -780, FC badge +672, Spoof +28, Compat Pick / PD Trigger Offer unit colours +300, rest +4), data/bss unchanged, 1440 B flash free). Badges stay on Home, Link and the charger test's Running and Results; PD Limit, Compat (rows and Pick, V/A keep unit colours), twin detail and Details, PD Trigger (list and Offer row), charger-test Steps rows, PD Spec and PD Stress grids read the kind word as text (`RowSpec::badge` and `kv_row_kind` gone; `ResultRowSpec::label_kind` set by the charger test's grid only). New blue FC badge (#5b8cff, the protocol word inside: QC2/QC3/QC3+/QC2B/QC3B/AFC/FCP/SCP/VOOC/SVOOC/SVOOC65/UFCS/VIVO, MI for Xiaomi) on Home's protocol row and the Graphs info row (`[QC3] 3.6-12V`), the Results best line (`PD3.0 [QC3] 5V [UFCS] 15W [MI] 55W`) and the Results grid's Xiaomi row (`[MI]`, grey while no cell ran). Spoof page: only the armed identity is a filled square; the charger test's pick is hollow with the dim `test` tail (the Cable step keeps its filled pick). Fixed on the way: disarming on the Spoof page left "ED" of ARMED beside OFF (State row now clears). Renders: `runs/badge-scope/contact.png` (before/after), `runs/badge-scope/png/`. Open: the Link Cable slice EPR placement (question to the coordinator). Validate on a real K2: Home with a QC3 charger and an inline SVOOC phone (blue badge + value, portrait and landscape, grey on LAST); Charger results after a run with QC/UFCS and a Xiaomi charger (best line badges, `MI` row, grey when the chain is skipped); PD Limit, Compat, twin detail and PD Trigger show words, no badges; Spoof page with an armed identity and a different charger-test pick (one filled square, `test` tail), then disarm (State reads OFF only). **HW 2026-12-04 partial** (1.3.0-917-3fe62d09, no charger, held data, k2-qa, `runs/qa-badge-scope-1204/`): Link badges grey on LAST, Results PD/PPS badges + best line `PD3.1 [PPS] 21V 3A` + grey `MI` row, PD Limit / Compat / twin detail / Steps rows as text, Spoof all hollow with the `test` tail and State `OFF`: pass. Not seen: the blue FC badge (no QC/UFCS run held), Home badge (held protocol CC 9V), PD Trigger list, PD Spec grid, rotations. Side notes: saved-card grid OK shows the row toast under the strip verb `View` (by design, cards keep no steps; the verb may mislead); `k2_remote state` names PD Spec / Compat as connection tabs.

- **Web offer-kind badges** (2026-12-03, `k2/web-badges` 28570e1b + follow-up; all node tests 607/607 incl. Chrome at 1280 and 420 px, **not HW verified** over live WebHID). One kit badge (`K2Kit.kindBadgeHtml`, `.k-kb`, tokens `--k-kind-*`: PD #d9c800, PPS #19c7d6, AVS #b47cff, EPR #ff6f8f, black text, grey off) wherever the web names a PD offer kind: Link chips, Home/Link contract and offers, Charger offer groups (SPR -> PD, empty group grey) and source caps, PD Limit rows (Off: grey), Offer details type column, PD Trigger, PD Limit, PD Spec families, charger-test/card grid (the badge on every strip line, the chip reads the range only; live and report), the card best line, Charger capability chips, twins, report cards (skipped kind grey) and `/r/` records. An EPR AVS reads AVS; a fixed PDO above 20 V or at position 8+ reads EPR. QC/AFC/FC stay text; cable badges and section heads out of scope. Screens `runs/web-badges/png/`.
- **Web badge scope follows the K2 split** (2026-12-04, `k2/web-badge-scope`; node tests 598/598 incl. Chrome, **not HW verified** over live WebHID). Kind badges stay in the visual areas only: Home/Numbers/Lines readouts, Link slices and contract/offers, Charger, Cable, Sink, charger-test Running/Results and report cards. Plain text again: PD Trigger offers, PD Limit (overview, steppers, Draft), Twins (Position, grid, prediction Contract), PD Spec (families, option, `PD steps`, APDO passes). New blue FC badge (`--k-kind-fc` #5b8cff, `K2Kit.fcBadgeHtml` / `fcTextHtml`, `kindTextHtml(s, off, true)`): the live "fast charge" readout, both Results best lines (`PD3.0  [QC3] 12V  [UFCS] 15W`), the Xiaomi grid row label `[MI]`. PD, BC and Apple divider words stay text. Link Cable slice mirrors the K2 `stack_cable`: watts hero, LIMIT chip when the cable limits, rating key (EPR badge for an EPR cable: flag + 50 V + 5 A, else 5A / 3A) with volts and amps, then speed; the Cable head shows the EPR badge too. Compat has no web page. Spoof: N/A, the web panel has no double pick (its square is the action cursor). Shots `runs/web-badge-scope/{before,after}/`.
- **Web UI `#charger` / `#link` EPR classification & survey EPR offers (`DEBUG_EPR_INFO`)** (2026-12-03, `k2/integ`; `test_k2kit.mjs` + `test_k2proto.mjs` + `test_ctgrid.mjs` 304/304, Chrome web tests 43/43, **not HW verified** over live WebHID). (1) Added `isEprPdo(p)` (`p.type !== "pps" && p.max_mv > 20000`) in `tools/web/k2kit.js`, `tools/web/k2report.js`, and `tools/web/k2.html` so 21 V SPR PPS is no longer mislabeled as `EPR`. (2) Added `CMD_DEBUG_EPR_INFO` (`0x28`, op `0`) + `decodeRawPdo`/`decodeEprInfo` in `tools/web/k2proto.js` and `shownPdos()` in `tools/web/k2.html` (`make web-sync` synced) so `#charger` merges K2's survey EPR offers (`28V 5A`, `AVS 15-28V`) into `SOURCE CAPS` and `OFFERS` while keeping `S.pdos` untouched for PD Trigger and wire `Offer details`.

- **Light-run chip/summary parity, EPR PDP wattage parity (`140W`), and non-blocking Spoof reads** (2026-12-03, `k2/integ`; `test_ui_connection_page` 319,294/319,294, `test_ctgrid.mjs` 42/42, `test_k2kit.mjs` 95/95, Chrome web tests 43/43, and `make docker-build K2_WERROR=1`, **not HW verified** on real K2 / live WebHID). (1) `tools/web/ctgrid.js` & `tools/web/k2.html`: matched `result_layout.hpp` so Light-run `advertised` PD/PPS/AVS skips roll up green (`pass`) and `light run: not asked` renders as `none` without strikethrough; `ctFinish()` counts `advertised` separately from `skip`. (2) `src/ui/ui_connection_page.cpp` (`stack_charger`) & Web UI (`k2.html`, `k2kit.js`, `k2dash.js`, `k2report.js`): used `Source_Capabilities_Extended` (`epr_pdp_w` / `pdp_w`) and `raw_header` on Link overview Charger slice, `#link`, `#charger`, and `Offer details` instead of SPR-only PDO max (`105W`/`63W` vs `140W`). (3) `src/ui/ui.cpp` (`Ui::auto_read_block`) & `tools/web/k2.html` (`refreshCables`): removed `emk_spoof::active()` from `auto_read_block()` (keeping `fusb302::ra_active()` for test runs) (reverted 2026-12-03 on `k2/link-epr` cf4c93d5, review finding: the survey's SOP questions share the transmitter with the spoof's answers; the spoof blocks the auto read again, a Refresh still surveys over it, each survey step after 1 s with no SOP' message; the questions inside one wire step are not paused) and isolated each cable/card/spoof read in `refreshCables()`.

- **Web UI Spoof list built-in cable profiles (`EPR 50V 5A`, `Xiaomi 6A`, `OnePlus 100W`)** (2026-12-03, `k2/integ`; 21/21 in `test_k2pages.mjs` plus 13/13 in `test_weblayout.mjs` & `test_webparity.mjs`, **not HW verified** over live WebHID). Added `P.CT_BUILTINS` entries (`builtin:1`, `builtin:2`, `builtin:4`) to `savedPanel()` in `tools/web/k2.html`, added `selectedBuiltin()`, enabled `SPOOF` (`S.k2.emSpoof("builtin:N")`) for built-ins, and kept `RENAME`/`DELETE` disabled for built-in profiles.

- **Web UI `#charger` `ResultGrid` Offers with voltage chips and current brackets** (2026-12-03, `k2/integ` `b3bc2c49`; 69/69 Node + headless Chrome tests across `test_k2kit.mjs`, `test_weblayout.mjs`, and `test_dashreport.mjs` at 1280 px & 420 px + `1280×900` screenshot inspection, **not HW verified** over live WebHID). Added `offerGridLines(pdos, pos)` in `tools/web/k2kit.js`, set `#c-pd { --k-rg-max: none; }` in `tools/web/k2kit.css`, and updated `paintCharger()` in `tools/web/k2.html` (`make web-sync` synced) so `#chg-offers` renders K2-style `ResultGrid` voltage chips and current/wattage brackets with the active contract highlighted in green.

- **Web UI `#test` on-demand single step-curve inspector** (2026-12-03, `k2/integ` `b162f5dc`; 22/22 Node + headless Chrome tests across `test_ctpage.mjs`, `test_dashreport.mjs`, and `test_weblayout.mjs` at 1280 px & 420 px, **not HW verified** over live WebHID). `tools/web/ctgrid.js`, `tools/web/k2kit.js`, `tools/web/k2kit.css`, `tools/web/k2dash.js`, & `tools/web/k2.html`: emitted `data-steps` on `.k-vc` chips, hid `#rd-curves` by default (`ctPick(null)`), and re-wired grid chip clicks to open a single framed `Step curve` inspector card on demand with a `Close` button (dropped the polled vertical VBUS gauge since web poll cadence is too coarse).

- **Web UI K2-parity Sweep step, `#battery` controls, and `#k2` FS Check/Scrub** (2026-12-03, `k2/integ` `c00d30c9`; 227/227 Node + headless Chrome tests across `test_k2proto.mjs`, `test_ctpage.mjs`, `test_weblayout.mjs`, and `test_webparity.mjs` at 1280 px & 420 px, **not HW verified** over live WebHID). (1) `#test`: added `#ctr-sweep-row` (`Sweep step`: 100 mV, 200 mV, Phone, 20 mV) shown when `Depth = Deep`, synced with and persisted via `CMD_SETTINGS` `sweep_resolution`. (2) `#battery`: added `batteryStart()`, `batteryEnd()`, `batteryNext()`, and `batteryFinish()` in `tools/web/k2proto.js` (synced into `tools/web/k2.html`) and wired `START CHARGE` / `START DISCHARGE` (when idle) and `END PHASE` / `NEXT PHASE` / `FINISH RUN` (when active) in `paintBattery()`. (3) `#k2`: added `FS CHECK` and armed `FS SCRUB` buttons inside `#c-memory` calling `fsCheck()` and `fsScrub()`.

- **Web UI `#test` Charger Test Depth (`Light` / `Medium` / `Deep`) and Presets (`All tests`, `PD only`, `Legacy only`, `Vendor modes`, `Custom`, `Keep K2 selection`)** (2026-12-03, `k2/integ` `04906350`; 242/242 Node + headless Chrome tests across `test_k2proto.mjs`, `test_ctpage.mjs`, `test_k2pages.mjs`, and `test_weblayout.mjs` at 1280 px & 420 px + desktop/mobile screenshot inspection, **not HW verified** over live WebHID). Added K2-parity Depth segmented picker (synced with and writing `test_level` via `CMD_SETTINGS`) and Preset segmented bar + `<select>` (`All tests`, `PD only`, `Legacy only`, `Vendor modes`, `Custom`, `Keep K2 selection`) in `tools/web/k2.html` & `tools/web/k2kit.css` (2-column preset fold under 700 px), wired to unit checkboxes, `#ctr-plan` confirmation summary, and `ctStart()`.

- **Web UI preserve open `<details>` (`Every recorded field`) in `K2Dash.put()`** (2026-12-03, `k2/integ` `c99f465b`; 16/16 Node + headless Chrome tests across `test_dashreport.mjs` and `test_weblayout.mjs` including a 1500 ms poll-tick regression check on `#rd-card details.r-all`, **not HW verified** over live WebHID). Updated `put(id, html)` in `tools/web/k2dash.js` (synced into `tools/web/k2.html`) to compare against `e._k2Html` instead of `e.innerHTML` (which changes when `<details open>` is toggled by the user) and to restore open `<details>` state by `<summary>` text when `html` genuinely updates.

- **Web card decoder `REASONS` sync for `LinesOpen` (54) and `NotBbk` (55)** (2026-12-03, `k2/integ` `2ccd0241`; 62/62 Node + Chrome tests across `test_webcard.mjs`, `test_cardpage.mjs`, and `test_dashreport.mjs`, plus 24/24 real K2 saved card payloads decoded via `k2_remote` + `card.js` `decodePayload` including Card #1 `XIAOMI 100W`, Card #17 `LinesOpen`, and Card #22 `VID 3188 96W`; live WebHID Chrome click-through pending). Added `"D+/D- open: flip or data cable"` (54) and `"VID not OPPO/OnePlus/vivo"` (55) to `REASONS` and `"lines open"` / `"other vendor"` to `groupWhy()` in `docs/site/r/card.js` (synced into `tools/web/k2.html`), fixing `"The card is damaged (a reason is out of range)."` on saved charger cards.

- **Web UI tactile button styling for interactive navigation/list rows and `.k-slice` cards** (2026-12-03, `k2/integ` `46251034`; 43/43 Node + headless Chrome tests across `test_dashreport.mjs`, `test_k2pages.mjs`, `test_weblayout.mjs`, and `test_webparity.mjs` + desktop screenshot inspection on `#charger`, `#tools`, `#link`, `#settings`, **not HW verified** over live WebHID). Updated `tools/web/k2kit.css` (and synced `tools/web/k2.html`): boosted `--k-btn-bg`/`--k-btn-hover`/`--k-btn-border`/`--k-btn-hi` contrast, styled interactive `.k-its:has(> a.k-it, > .k-it[data-item])` rows (`a.k-it`, `.k-it[data-item]`) as raised beveled buttons with cyan chevrons, active `.k-cur` cyan highlight, and recessed dashed `.k-it.k-nw` placeholders (while keeping read-only `Offers` and `kv` readouts flat), and framed `#link` `.k-slice` cards as raised button cards.

- **Web UI unified balanced `.k-sec` multi-band layout across all menus** (2026-12-03, `k2/integ` `2bc0426c`; 43/43 Node + headless Chrome tests across `test_dashreport.mjs`, `test_k2pages.mjs`, `test_weblayout.mjs`, and `test_webparity.mjs` at 1280 px & 420 px + desktop screenshot inspection across `#home`, `#cable`, `#sink`, `#k2`, `#log`, `#settings`, `#twins`, `#pdlimit`, `#battery`, **not HW verified** over live WebHID). Extended the balanced `.k-sec` card-and-band system across `tools/web/k2.html` and `tools/web/k2kit.css`: `.k-g2 > .k-sec:not(.k-span)` equalizes two-column card heights on `#charger`, `#cable`, `#sink`, `#k2`, `#pdlimit`, `#battery`, and `#link`; `#home` frames its V/A/Cells block in `.k-sec` and moves `Offers` into a full-width `#hm-offers` 2-column band; `#cable` and `#sink` promote `E-marker`/`Learn`/`Saved cables` and `Identify`/`Lab tools` to full-width bands below equal-height Row 1 cards; `#log` uses a single full-width `.k-g1` stack; `#twins` frames `#tw-list` (with `kitPick` recognizing `#tw-list`) and wraps `#tw-det` sections including `Manage`; `#settings` frames `K2 settings` and `Web only` as separate `.k-sec` cards.

- **Web UI balanced `#charger` multi-band layout and full-width `Offer details`** (2026-12-03, `k2/integ` `ca3d5d07`; 43/43 Node + headless Chrome tests across `test_dashreport.mjs`, `test_k2pages.mjs`, `test_weblayout.mjs`, and `test_webparity.mjs` at 1280 px & 420 px + desktop/mobile screenshot inspection, **not HW verified** over live WebHID). Replaced the two-stack `#charger` layout in `tools/web/k2.html` & `tools/web/k2kit.css` with a 4-band grid: equal-height `Info` and `Actions` cards side by side on row 1, a full-width 2-column `Offers` card (`#c-pd`, collapsing to 1 column under 700 px), a full-width `Offer details` card (`#c-pd-det`) unlocking `K2Report.offersHtml()`'s wide desktop 2-column metadata + 7-column Offers table + 5-column Caps rules, and a separate full-width collapsible `PDO words, fake caps (web only)` card (`#c-pd-fake`).

- **Web UI Anodized Lab Instrument redesign, zero hover fan-out, and clickable row notes** (2026-12-03, `k2/integ`; 378/378 Node + headless Chrome tests, 3/3 `test_web_html.py`, and 1280px/420px visual + live CDP hover/click verification, **not HW verified** over live WebHID in Chrome). (1) `tools/web/k2kit.js`: moved `.k-rl-note` inside `.k-rl-row` and `.k-it-note` inside `.k-rw.k-it` so clicking extended note text triggers the parent row with zero dead-click zones; added `tone` (`primary`/`danger`) support to `actionCellHtml`/`actCell`. (2) `tools/web/k2.html`: removed `#tools` hover fan-out (`paintTools` no longer injects inline notes on hover; `mouseover`/`focusin` toggles `.k-cur` in place and updates `#tools-det` with a wrapping description banner), added semantic action tones in `acell()` and input placeholders (`#sv-name`, `#cd-name`, `#tw-name`, `#term-in`). (3) `tools/web/k2kit.css`, `k2report.css`, and `k2.html`: applied the Anodized Lab Instrument visual system separating raised beveled buttons (with cyan primary, crimson danger, amber armed, and recessed disabled states) from recessed dark-well text inputs, textareas, and chevron selects, with framed chassis panels, pill segmented pickers, and borderless masthead titles (`make web-sync` synced). (4) `tests/test_k2kit.mjs` & `tests/test_weblayout.mjs`: added regression checks for notes inside rows and zero height/top shift on `#tools` hover. Validate over live WebHID on a real K2 in Chrome.

- **Web UI dense `#numbers`, `#graph` Y/X scales, and balanced `#charger` columns** (2026-12-03, `k2/integ`; 95/95 Node + headless Chrome tests at 1280 px & 420 px + visual inspection, **not HW verified** over live WebHID). (1) `paintNumbers()` in `tools/web/k2.html` & `k2kit.css`: replaced the 72 px single-column V/A/W stack with a compact 3-up `32px` live header (`k-nb-vals`) above a 2-column `DetailPage`-parity grid (`Totals & session`: Energy, Charge, Timer, Load R, Flow, Peak W, Mean W, Min V; `Link & lines`: Contract, Max offered, Cable, Fast charge, D+/D-, CC1/CC2, Board NTC, MCU temp). (2) `trendSvg()` in `tools/web/k2kit.js`, `k2kit.css`, and `k2.html`: added optional `scale: { unit, dec, winMin }` rendering Y-axis hi/mid/lo labels, horizontal gridlines, and X-axis time ticks (`-Nm`, `-N/2m`, `now`) on `#graph` and `#home`'s Trend chart. (3) `tools/web/k2.html`: moved `Offer details` (open by default) and `PDO words, fake caps` into the right column of `#charger` (`#c-pd-det`) to balance the two-column layout.

- **Web UI `#sink` live Sink PDO loading, standalone `Reset & re-read`, and `Revision` formatting** (2026-12-02, `k2/integ` `815d62ca`; 34/34 headless Chrome tests + live K2 `CMD_IDENTIFY_DEVICE` op 1/0 on connected Pixel 11 Pro returning 3 Sink PDOs `5V 3A`, `9V 3A`, `PPS 5-11V 3A`, `PD 3.1 v1.8`, **not HW verified** over live WebHID in Chrome). (1) `refreshIdent()` in `tools/web/k2.html` now reads `S.k2.identifyDevice(0)` when `#sink` is open so held standalone Sink PDOs appear immediately without clicking `IDENTIFY` first. (2) `ACTS.resetlink` on `#sink` when not inline runs `S.k2.identifyRun({ confirm: false })` (instead of `link_reset`'s charger rescan) and updates `K.identify`, `K.ident`, `K.match`, and the footer count. (3) `paintSink()` shows `"N sink PDOs"` and the `ResultGrid` of Sink PD levels at the top of `#sink` when no inline contract request is active, and `identPanel()` formats `p.revision` as `PD X.Y vA.B`.

- **Web UI compact step box, `Req limit` label, and `Reset & re-read` refresh** (2026-12-02, `k2/integ` `87e04cad`; 70/70 Node + headless Chrome tests, **not HW verified** over live WebHID). (1) `tools/web/k2report.js` & `k2report.css`: `stepBoxHtml()` merges `Measured` + `Window` into one row (dropping duplicate `Reading`), merges `PDO` + `RDO` into one `Wire` row (wrapping cleanly at 420 px via `.r-kv .k-kv-v`), and renames `Draw` to `Req limit` (`limit` in `stepsTable`) to reflect `r.request_ma` rather than measured current. (2) `tools/web/k2.html`: `ctFinish()` drops the redundant `Failed steps:` bullet list in `#ctr-summary`; `ACTS.resetlink` waits ~1.5 s after Hard Reset and refreshes `refreshPdos()`, `refreshMatch()`, and `refreshIdent()`, reporting the re-read sink request or completion in the footer.

- **Web UI polish: button/input separation, open `<details>` preservation, and `#sink` PD levels / `SAVE AS TWIN` fixes** (2026-12-02, `k2/integ` `6b5a8259`; 378/378 Node + headless Chrome tests, **not HW verified** over live WebHID). (1) `tools/web/k2kit.css`, `k2report.css`, and `k2.html`: buttons use elevated `--k-bg2` (`#212021`) with hover tint while text inputs/selects/textareas use recessed `--k-bg` (`#000`) with a 2 px bottom rule. (2) `tools/web/k2.html` `renderChargerTest()` hashes the rendered snapshot on `box.dataset.sig` and preserves `details.open` across poll ticks so `"Every step with its evidence"` no longer closes on its own. (3) `tools/web/k2.html` `identPanel()` decodes `p.sink_pdos` arrays into a `ResultGrid` of Sink PD levels (`twinGridLines`), `ACTS.twsave` handles confirmed standalone `identifyRun` + immediate `save_held` returns cleanly, and `#sink` polls `refreshTwins` and shows `PD Trigger` / `FC Trigger`.

- **Web UI `#test` plan-read freeze, step curves, sweep graphs, and Tools/Ring parity** (2026-12-02, `k2/integ` `09245dd8`; 385/385 Node + headless Chrome tests, 44/44 real K2 charger-test rows decoded, and real K2 `transcap` SVG rendered, **not HW verified** end-to-end in a user WebHID browser session). (1) `tools/web/k2proto.js` `decodeChargerTest()` now only enforces the `why === 20` SKIP check on revision probes (`code` 16..18) instead of UFCS/VIVO (`code` 14..15), matching `tools/k2_remote.py` and unblocking `"Reading the test plan: 3 of 44 steps"` and `ctFinish` / `Refresh results`. (2) `tools/web/k2.html` `ctTick()` reads step captures *after* `ctRead()` drains queued rows, and `ctFinish()` triggers `K2Dash.ctTick()` so step curves get final verdicts/readings and stored failed captures. (3) `tools/web/k2report.js`, `k2report.css`, and `k2dash.js`: raised `chartSvg()` plot top `T` to `68` so `Trigger` labels (`lane.trg = 59`) never overlap the curve/band, added non-colliding Y-axis min/max/set labels and adaptive X ticks, made `.r-ch` SVGs responsive (`width: 100%; height: auto` for full charts, fixed `width`/`height` for thumbnails), sized `sweepsHtml()` grid (`k-stk` / `r-g2` / `r-g3`) to graph count, widened `.r-stw` `WINDOW`/`OFFSET` columns (`152px`/`96px`), and used unsigned 32-bit `micros()` wrap in `curveOf()`. (4) `tools/web/k2kit.js` and `k2.html`: aligned 9-stop `RING` (moved Battery under Tools), grouped Tools into `PD` and `Other` sections, and updated titles (`PD Trigger`, `FC Trigger`, `Sink library`). Validate in Chrome over WebHID on a real K2: run a full `#test` charger test and verify all steps load, step curves render with labels above the plot, and `ctFinish` completes cleanly.

- **Link -> Charger Actions: add PD Spec** (2026-12-02, `k2/integ`; host tests and full 10/10 `make gate`, **not HW verified**). Added `PD Spec` (`K::Tool, 14`, `#if K2_PDSPEC`) to `bench::actions(Place::Charger)` between `Test charger` and `Library` (`0 B` `.bss` growth). Validate on a real K2: open `Link -> Charger -> PD Spec`, confirm it opens `PdSpecPage`, and press `BACK` to return to Charger Actions.

- **Unified fast rounding API (`k2::round`) & Link 50W vs Charger tab 49W fix** (2026-12-02, `k2/integ` `006ecd2e`; full 10/10 `make gate` including `test_round` 39/39, `test_offer_rows` 148/148, `test_rd_intent` 1219/1219, `test_readout_fmt` 46/46, `test_ui_connection_page` 319277/319277, Python/Node tests, ASan/UBSan and ARM `docker-build K2_WERROR=1`, **not HW verified**; `text=807516 B` [+24 B vs `86999b56`], `data=4 B`, `bss=111184 B` [+0 B], hot block `229940 B` / `14744 B` left in zero-wait window, RAM free `12440 B`, PSP `2824 B` free). Root cause: Link Overview (`stack_charger` -> `put_hero_w` -> `readout::short_watts`) rounded half-up (`49500 mW -> 50W`), while Charger tab (`place_ident` -> `offers::hero_w`) and 13+ other UI/remote/PD sites truncated `mw / 1000` (`49500 mW -> 49W`), alongside ~30 duplicated ad-hoc rounding expressions. Added header-only integer-only `include/k2/core/round.hpp` (`k2::round`: half-away-from-zero `div_u32`, `div_u64_to_u32`, `mul_div_u32`, `div_i32`, `snap_u32`, `mw_to_w`, `mw_to_dw`, `mv_ma_to_mw`, `mv_ma_to_w`, `mv_to_v`, `ma_to_a`, `milli_to_tenths`, `milli_to_hundredths`, `div10_i32`) and migrated all wattage/voltage/current rounding sites across Link, PD, Twins, Compat, Home, Wizard, Tools, Diag, Remote, and Charger test. Validate on a real K2: attach a 49.5 W charger (e.g., 11 V x 4.5 A PPS with no SCEDB) and confirm Link Overview Charger slice and Charger tab hero both show `50W`.

- **Compat: Source + Cable + Sink prediction; Link libraries renamed "Library"** (2026-12-02, `k2/integ` `2d94bce8`..`32f9418e`; full 10/10 `make gate` including C++/Python/Node tests, ASan/UBSan and ARM `docker-build K2_WERROR=1`, **not HW verified**; `text=807400`, `data=4`, `bss=111184`, app image `810160` B ending at `0x080C94B0` / 6,992 B flash free, hot block `229,964` B / 14,720 B zero-wait headroom, RAM above `.bss` `12,440` B free, PSP stack `2,824` B free; `sizeof(CompatPage) = 424 B`, **0 B `.bss` growth** inside `kLongestMenuChain`). (1) **Core & storage**: `ListTag` v2 sidecar writes raw unclamped PDOs (`ListTag::clamped` marks legacy v1 sidecars, `unclamp_v1()` recovers full currents from the card, `to_source_caps()` builds `pd::SourceCaps`, and `same_list`/`list_hash`/`diff_lists`/`make_warn` normalise on the fly); `report_card::hw::entry_for()` / `load_caps()` and `storage::lib_find_current()` / `twin_find()` provide Library lookups for live-port pre-fill; header-only `k2::compat::evaluate()` (`include/k2/twin/compat.hpp`) reuses `twin::predict` across Source PDOs, Cable spec (Library record or built-in `Plain 3A` / `5A 20V` / `5A 50V EPR`), and Sink twin to produce `Outcome` + per-PDO verdicts (`Pick` / `Ok` / `CableCaps` / `Unused`). (2) **UI & naming**: Link Charger, Cable and Sink saved lists renamed `"Library"` (Tools `"Twins"` -> `"Sink library"`). Entry points added on Charger card (`Mode::Compat` before Delete), Saved cable Detail (2-row action selector `Compat` / `Delete cable`), and Sink twin Detail (`kActCompat`), pre-filling the caller's slot and any live-port Library matches (cable defaults to `Plain 3A`). Option B **Setup** view uses a 3-slice `kit::Stack` (Source / Cable / Sink) with no CHECK button, auto-evaluating into **Result** as soon as all 3 slots are filled; **Result** shows the verdict band, predicted contract + W of source max, bottleneck, and a `RowList` of every PD source PDO (`Pick`/`Ok`/`CableCaps`/`Unused`). `Menu::Compat` mirrored in `tools/k2_remote.py`, `tools/web/k2proto.js`, and `tools/web/k2.html`. Validate on a real K2: enter Compat from Link Charger, Cable, and Sink Libraries with saved cards/cables/twins; verify live-port pre-fill, auto-check into Result, picker round-trips, portrait/landscape legibility, and heartbeat `stack_free`.

- **FUSB302 I2C NACK storm fix + runtime bus recovery / fast->slow fallback** (2026-12-02, `k2/integ`, `123fcc63`, `77453277`; host tests `test_i2c_retry`, `test_fusb302_scan`, `test_world_replay`, `test_logdb`, `check_strings` and ARM `docker-build K2_WERROR=1` only, **not HW verified**; `text=796244`, `data=4`, `bss=111172`, app image `799004` B ending at `0x080C691C` / 18,148 B flash free, hot block `__hot_end=0x0803C508` / 15,096 B free, RAM above `.bss` `12452` B free). Root cause from `runs/hw-val-20261202-charger/stream-attach/`: (1) `fusb302::service()` treated `Rx::Fail` (I2C NACK reading `STATUS1`/FIFO) as `g_rx_nonempty = true`, updating `g_last_rx_ms` (poisoning `quiet_since`), emitting fake `TRACE POLL RX FIFO non-empty` records via `pdtrace::poll_gap()`, and spinning all 8 passes (8x NACK amplification); now `Rx::Fail` breaks both inner `pkt` and outer `pass` loops before touching `g_rx_nonempty`, `g_last_rx_ms`, or `pdtrace::poll_gap()`. (2) `i2c::recover(Bus)` is now exported (cold flash) and `i2c::retry::NackGuard` (`kThreshold = 6`, `kCooldownMs = 100` ms) resets on any successful `fusb302::detail::rd()` and invokes cold `bus_nack_recover()` on consecutive `Rx::Fail` bursts to run `i2c::recover(Bus::Fusb)` (rate-limited to 1/100 ms) and step `FusbSpeed::Fast -> Slow` once (`K2LOG` id 874). (3) Datasheet refinements (`77453277`): `bus_nack_recover()` steps `FusbSpeed::Fast -> Slow` *before* `i2c::recover(Bus::Fusb)` so the 9 SCL recovery pulses + STOP run at Slow (~350 kHz), reads `kPower` afterward to detect a silent POR (`pwr != kPwrAll`, `K2LOG` id 875) and restore `phy::passive_config()` (preserving `kSwitches0`), `apply_rd()`, `write_sw1()`, and `clear_irqs()` without clobbering active session flags, and calls `flush_rx()` after any successful post-recovery `kPower` read to clear partial RX FIFO frames. Validate on a real K2 with the hiccuping charger / `pd attach`: no 8x NACK amplification, no fake `TRACE POLL` flood, `i2c.speed` steps to `slow` with one `[FUSB302] I2C NACK burst` log on sustained NACKs, silent POR restores registers cleanly, and `stack_free` unchanged.

- **Offer-kind badges on every screen; Compat Result rows by marker + note** (scope narrowed 2026-12-04 to Home, Link and the charger test's Running / Results: see `k2/badge-scope` above) (2026-12-03, `k2/kind-badges`; `make gate-quick` passed, **not HW verified**; image +2696 B over its base, 2100 B flash free after the rebase onto `2c1c78bf`: kit + Compat +652, ResultGrid strip +260, grid range lines + shape fix +288, PD Trigger +236, Steps +24, Home +156, Graphs +80, twin +36, Link sheet keys + Charger head chips + PD Limit labels +208, Results best line +292, Running step chip + unit cells +464; hot block +1328 B, 13820 B left; bss +0). One kit painter (`kit::draw_kind_badge`, the Link Stack's box) for `PD` / `PPS` / `AVS` / `EPR`: RowList rows (`RowSpec::badge`), the ResultGrid label strip (a range line's kind is its label, the cell reads the volts), a KvTable value (`kv_row_kind`), Home's protocol row, the Graphs info row, twin detail facts, the Link Charger / Sink sheet keys (SPR fixed reads `PD`), the Charger head's capability chips (filled), the Charger results best line, Running's step chip and unit cells (`[AVS] 12V`, `ResultCell::kind`). PD Limit's rows read `PD` / `PPS` / `AVS`, PD Spec's CAPS fixed check reads `PD`. Compat Result: badge + value rows with no tail word, the marker carries the verdict, the focused row's note says it in words; Pick is badge + V + A in unit colours, no watts. PD Trigger's fixed offers read `PD` / `EPR` (was `FIX`). An offer the cable blocks by voltage notes "Cable blocks it above 20V". Stays text by the user's pick: revision, notes, toasts, footers, box titles, tool names, `Var` / `Bat`, the `Used` row, Review lines, the collapsed `Skipped` cells. Renders `runs/kind-badges/png/`. Validate on a real K2: Home with a PD and a PPS contract (badge + CC word, grey on LAST, QC stays text) in portrait and landscape; Charger results and a card's grid and Steps; PD Trigger offers and the edit table; PD Limit (PD / PPS / AVS badges, "cut by PD"); Link > Charger and Sink sheets (badge keys, grey on "none" and on LAST) and the Charger head chips; the Results best line in landscape; Running on a PPS and an AVS step (chip and column badges, all rotations) with heartbeat `stack_free`; PD Spec results (CAPS `PD` badge); a twin's detail and Details; Compat Result with a 3 A cable (amber marker, "Cable caps it at 3A"); heartbeat `stack_free` on Compat and Steps.

- **Review fixes for `12eb0105..059ed164`** (2026-12-03, `k2/fw-review-fixes`; targeted host tests and ARM `docker-build K2_WERROR=1` only, **not HW verified**; text -600 B vs `059ed164`, bss +4 B). `5de57a4e`: NACK recovery flushes the RX FIFO only after a chip POR, counts into `fusb_err` (heartbeat `[FUSB] ... rec=`), a STATUS1 NACK streak is counted beside good reads, and the bus returns to Fast after 2000 clean polls (at most 3 times). `4a778ba9`: the twin predictor compares offers in mW (9 V 2.22 A no longer reads "charger limits" against itself); a v1 card's unclamp trusts the card's fixed current. `e53356d1`: a stored Long Back target from the ten-page ring is remapped (Battery -> Tools, Log, K2); byte 8 bit 5 marks today's numbering. `48a2b4a1`: the Link revision chip reads `PD3.x` for a bare rev-2 header. `62183ec9`: Compat and its entry points on kit parts (verdict band, plain Limit value, no row tails, worst-case strings fit in 4 rotations), Saved cable Detail steps cables again with an Actions list, the Cards Compat stop is a drill-in row and is left out at full menu depth. `78f0131e`: `run_view` rounds bounds signed. Validate on a real K2: `pd attach` on the hiccuping charger and watch `rec=` and the "fast timing again" line; Settings > Long Back after an update from 1.3.0; Link chip on a plain PD3 charger; Compat from Charger results, Saved cables > Actions and Twins in portrait and landscape; PD Spec > Last result > down past the last check goes to Delete; heartbeat `stack_free` on Compat.

- **PD 3.2/3.3 caps rules, sink RMDO, and Connection page badge alignment** (2026-12-02, `k2/integ`; host tests `test_pdspec_plan`, `test_pdspec_engine`, `test_pdspec_result`, `test_pdspec_analyze`, `test_pdspec_judge`, `test_pd_sink`, `test_pd_sink_replies`, `test_pd_sink_getcap`, `test_pd_version`, `test_ui_connection_page`, `check_strings` and ARM `docker-build K2_WERROR=1` only, **not HW verified**; combined with `77453277`: `text=796892`, `data=4`, `bss=111172`, app image `799652` B ending at `0x080C6BA4` / 17,500 B flash free, hot block `__hot_end=0x0803C600` / 14,848 B free, RAM above `.bss` `12452` B free). (1) `CapsIn::sel` in `caps_rules()` masks out ignored bits before `hit()` so `f.a`/`f.b` never latch from a masked-out lower bit (`Engine::caps_rules_now()` populates `in.sel` from `caps_sel_bits()`, removing post-hoc masking in `judge_order()`). (2) R3.3 `spr_avs()` accepts `present` and `r33`: a `> 45 W` non-EPS source throttled to `present <= 27000` that omits 20 V fixed and advertises 15 V SPR AVS no longer false-fails `max V want 20V` (matching `fixed_set()` and R3.3 Table 3.2). (3) Connection page Charger slice badge (`ui_connection_page.cpp`) derives its label via `pd_version::derive()` + `pd_version::label()` (from `spec_rev`, `epr`, PPS/SPR-AVS/EPR-AVS PDOs, and `ext.revision`, mixed into `dev_sig` so RMDO updates repaint it) instead of hardcoded `"PD3.1"` / `wire_revision_name()`. (4) `kSinkRmdo` bumped from `0x32100000` to `0x33100000` (USB PD 3.3 v1.0). (5) `docs/PD_SPEC_CHECK.md` synced for optional fixed voltage note wording, R3.3 throttled 15 V SPR AVS, and Sink-only R3.3 EPR AVS min voltage `16..8` (Table 6.17). Validate on a real K2: Link > Charger chip shows derived `PD3.0`/`PD3.2`/`PD3.3` (updating when RMDO arrives); PD Spec run on a PD 3.2/3.3 source and a throttled `<= 27 W` SPR AVS source checks cleanly.

- **Web UI twin learning fixes** (2026-12-02, `k2/integ`; host tests, Node protocol tests, Python web checks and headless Chrome fake-K2 tests only, **not HW verified**). `tools/web/k2proto.js` adds `CMD.TWIN` op 3 (`twinLearn`) and op 11 (`twinInlineStatus`, `twinInlineStart`, `twinInlineAbort`) with decoders. `tools/web/k2.html` (`ACTS.twsave`, `#twins`, `#sink`): (1) standalone `SAVE AS TWIN` automatically runs `identifyRun({ confirm: false })` when `twin-save` answers `BUSY` (no held record) and retries `twin-save`, plus `#twins` exposes `ASK DEVICE`; (2) inline `SAVE AS TWIN` polls `twinInlineStatus` until completion (showing phase/step progress, reporting interrogation failures such as `Charger resets when asked` / `Device did not answer`, selecting the saved twin, and re-reading the list/predictions); (3) `#sink` Actions gains `SAVE AS TWIN`. Validate on a real K2 over WebHID/WebUSB: standalone phone -> `#twins` -> `SAVE AS TWIN`; inline charger -> K2 -> laptop -> `#twins` -> `SAVE AS TWIN` (confirm) and `#sink` -> `SAVE AS TWIN`.

- **Link Overview slices in the Stack layout** (2026-12-01, `k2/link-stack`, 10424da5; host tests and ARM build only, **not HW verified**; text +3728 B with the slash/AVS follow-up, bss +8 B; static stack main loop 7432 -> 7632 B). Charger, Cable and Sink slices: tag band with chips, 66 px hero column (24 px W, "now NNW", dim foot: offer count, cable maker or "no e-mark", device name), right column of font-12 badge rows sorted by watts; equal-current fixed PDOs packed ("5/9/12/15V 3A 45W"); AVS rows read amps (PDP / top volts) plus the right W ("AVS 15-28V 5A 140W"); the live PDO always on its own row, pinned into the last slot before "+N more". Coloured offer-kind badges (accepted deviation, UI_SYSTEM 4.2 / 5.17). Renders `runs/link-stack/png/`. Validate on the K2: Baseus 140W inline -> Link Overview in portrait and landscape: rows sorted, live row focused, "+N more" with the live row pinned; OnePlus 120W (many offers) the same; PPS contract shows its range row live; a direct plug shows Cable "none"; stale (unplug) greys with LAST; heartbeat `stack_free` on the Link page. Hardware 2026-12-01 (1.3.0-769..776, Baseus bank inline behind the 140W): rows sorted, "5/12/15V 3A" packed, live row on its own row, cable 5A/USB/PAS rows, stale LAST grey. Landscape, "+N more" pinning and `stack_free` not checked. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: inline 45W PD3.x charger -> 20V 5A passive e-marked cable -> PPS sink shows 4 collapsed sorted rows (`PD 20V 2.25A 45W`, `PD 9/12/15V 3A 45W`, live green `PPS 5-11V 3A 33W`, `PD 5V 2A 10W`), `stack_low 6632 B` (`runs/hw-val-20261202-inline/link-overview.png`); landscape, `+N more` pinning, and direct-plug Cable "none" still unchecked.
- **Cable LIMIT judged in the live contract's kind** (2026-12-01, `k2/link-limit`, 184da50b; host tests and ARM build only, **not HW verified**; text +252 B, bss +12 B). HW 2026-12-01 (1.3.0-760): Baseus 140W -> K2 inline -> Baseus 10K bank on fixed 20V through an OPPO 20V 5A cable showed CABLE 100W `LIMIT` / "Bottleneck: caps link" because the charger's 105W is PPS 21V 5A. The Cable slice, the Pwr row and `k2_remote` sink now compare the best offer of the contract's kind (fixed for fixed / none, PPS or AVS APDOs otherwise); a cable carrying it by current and voltage never limits (a 20V cable carries PPS 21V). Headline stays 105W. The data-rate `cable_limited` still raises the same chip. Validate: that setup, Link page CABLE 100W without `LIMIT`; a 3A cable shows `LIMIT`. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: 20V 5A 100W passive e-marked cable (`0x00082042`, live `SOP'` confirmed after `link-reset`) shows no `LIMIT` on a live 3A/33W PPS contract (`runs/hw-val-20261202-inline/link-overview.png`); 3A cable `LIMIT` and 140W/105W PPS setup still unchecked.
- **Link live-row compat mark** (2026-12-01, `k2/link-compat-mark`, 857b6584 + follow-ups; host tests and ARM build only; text +436 B, bss +0, **not HW verified**). The Stack slices' live row (Charger: the contract; Sink: the request) drops the cyan focus bar + kFocusT (it hid the cyan amps, `runs/link-stack-hw/link3.png`) for a 5 px compat bar + tint (HW 2026-12-01: tint faint over the focused ground, bar widened from 3 px): judged within the requested kind: green when the ready request is the sink's top PDO of that kind (fixed: its volts at full current; PPS/AVS: in range at full current; no such PDO: mismatch bit clear), amber below it or on a Wait, red on the mismatch bit / Reject / no contract, grey before PS_RDY, the K2's own request by the bit alone, grey when undecided (fake PDOs, bit not retained) or stale. `live_compat` in ui_match. Renders `runs/link-compat-mark/png/`. Validate on the K2: bank on its 20V 3.25A best -> green; a 65W laptop on a 45W charger -> amber; 5 px bar reads in a focused slice; text legible on each tint. Hardware 2026-12-01 (1.3.0-776-df715df6, Baseus bank inline, runs/link-stack-hw/): green bar on the Charger and Sink live rows (bank 9V 3A, request only), 5 px bar approved by the user; stale greys with LAST. Amber, red and the focused slice not checked. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: green 5 px bar + dark green tint on live PPS Charger & Sink rows legible over cyan-tinted focused slices (`runs/hw-val-20261202-inline/link-focus-chg.png`, `link-focus-sink.png`), `unknown` rows have no bar; amber and red states still unchecked.
- **Identify: Get_Sink_Cap_Extended + dual-role mark** (k2/drp-identify, 2026-11-30; host tests and ARM build only, **not HW verified**). Identify asks Get_Sink_Cap_Extended right after Get_Sink_Cap (PD 3.x; Not_Supported / silence = skipped, the run goes on) and keeps the SKEDB (`IdStatus::sink_ext`); a twin learned from Identify keeps it (no format change). Dual-role mark (`IdStatus::dual_role`): CC toggling before the attach (`WaitKind::DualRolePort` latch), a current-drawing Sink PDO answered while it sources, or PDO1 bit 29. Shown in `identify-device` (`dual_role`, `dual_role_why`, `sink_ext`, `skedb`; remote op 3) and the Sink tab (`Role`, `PDP`, `Sink` rows). Not in the twin record (no spare bit). Validate: Baseus 100W bank alone on the bottom port, `k2_remote identify-device --json`: `dual_role: true` (cc-toggle, sink-pdo), `sink-cap-ext` answered or no_answer, Sink tab Role row; a wall charger stays `dual_role: false`. HW 2026-11-30 (integ f2bea4f1): Baseus bank answered SKEDB SPR min 5 op 100 max 100, why [cc-toggle, sink-pdo], Sink tab Role/PDP rows. Follow-up (not HW verified): twin Details `PDP` row; Identify's `Done, N/M answered` counts only asked steps; `from_identify` keeps the Revision. HW 2026-11-30: the bank inline behind the Baseus 140W lists 5/9/12/15V 3A + 20V 3.25A, same SKEDB 100W, asks 20V 5A; alone only 5V 3A. Round 3 (not HW verified): name and wants back on the sink PDOs (the SKEDB PDP may be the bank's output; the PDP rows stay as information); Learn, Re-learn and Sink `Save as twin` notes `Best inline: K2 on a charger`; a dual-role device learned alone toasts `Saved. Best: learn inline`. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: Twin 3 (`GOOGLE 33W`) Detail `Re-learn from device` note `"Best inline: K2 on a charger"` verified (`twin-details.png`); inline dual-role toast not re-tested.
- **START's list warning names the charger by its ID only** (2026-11-30, `k2/list-warn-id`, 5a1df92b 2124c1e6 c49c7887, host tests and ARM build only, **not HW verified**). HW 2026-11-30 (1.3.0-739): a Baseus 65W strip with no Discover Identity answer (card 23, 0000:0000) showed the List changed warning against a dock's card (card 22, 3188:5312) because both offer the PD default 5/9/15/20 V and the PDO-set similarity fallback matched the newest card of that voltage shape. Now the warning compares only against the card of the same stable id (VID:PID+XID); no id, no warning. Every Charger test START on a PD source with no real VID decoded yet reads Discover Identity + Source_Capabilities_Extended first ("Reading charger VID", 4 s cap; before only runs with VOOC / VIVO rows did, and an OPPO SVID no longer skips it), then the list check, then the run; OK and a repeated remote START are held during the read (the stage reads Review there, so `ct_start.py` presses OK again). PD Spec's START uses the same id-only check but reads no id before it (its run reads SCE itself). `Store::similar_list` / `ListTag::similar` removed. VID 0x3188 Shenzhen Xfanic Technology (XFANIC, oem) added to the vendor table. Validate on the K2: a charger with a card and no id answer (the Baseus 65W strip after the dock) starts with no warning; the dock with a changed list warns; START on a cold-id charger shows "Reading charger VID" briefly; VOOC / VIVO rows still skip on a non-BBK VID.
- **Charger results list scrolls without flash reads** (2026-11-30, `k2/results-scroll`; host tests and ARM build only, **not HW verified**; text +328 B, bss -320 B (page arena); static stack gate: main loop 7432 B, unchanged; list renders pixel-identical to k2/integ, `runs/results-scroll/{before,after}`). HW 2026-11-30 (1.3.0-739, 22 cards): passes up to 1.5 s per press. Cause: the kit RowList probes every row for a marker on each draw (the cards list has none), so the 10-slot row cache thrashed and each press re-read ~45 cards and ~16 spec sections (host: 2.2-11 MB of volume reads per press). Now one pass over the store (`rc::hw::each_row`) fills a record per row (title, T/S icons, tallies) in the open card's steps buffer, dropped on a store write or a card open; the focused note is built from it. Host, 22 cards with steps and 11 spec sections: per press 11 MB -> 0 B, list entry 11.6 MB -> 59 KB, BACK from a card 10 MB -> 59 KB; card open (OK) 25 KB unchanged (get, ext, group, list tags, steps: one read per open), unit moves 0 B. Validate: `k2_remote debug loop --reset`, Plus x3 on the 22-card list, `debug loop`: no pass > 50 ms; BACK from a card back to the list feels instant. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: verified on 21-card store (`Plus` x3 `loop_max_ms=7`, `worst_page=15` `worst_ms=6.572`, `over_20ms=0`; `BACK` from opened `XIAOMI 100W N2` card `77.285 ms` single pass; `cards-list.png`, `cards-open.png`).

- **README and user guide follow the 1.4.0 pages** (2026-11-30, `k2/docs-140`; docs and host renders only). Every K2 picture in `docs/img/ui` and `docs/guide/img` regenerated by the README recipe (now with `test_ui_pages`, `test_ui_connection_page`, `test_ui_capture` and a guide table); `ct-detail.png` replaced by `ct-toast.png`; `spoof.png` is now a host render (no Asked/Replied row). Text: step and check toasts instead of Detail pages, PD Spec groups, card titles and NOTES, Cable action order, Spoof counters in the shell, saved-cable rows, Twins Prove live / Learn from device, Diag keys, Test level notes, Resistance grade looks. Commits 269b3065, c7a0c668 and the follow-up. K2 retakes wanted: `spoof.png` (was a K2 screenshot, now a host render: the page changed); `fast-charge.png` (Pick list unchanged; only Review changed) and `pd-request.png` (page unchanged) kept.
- **Every-page UI pass** (2026-11-30, `k2/k2-pages`, cdcaaef9..37ed464c; host tests, `make test`, gate-quick and ARM build only, **not HW verified**; ARM build at 9382dcc5 vs fc39f79d: text 797504 -> 787452 (-10052 B), bss 111276 -> 111412 (+136 B, all `g_ui`); static stack gate: main loop 7416 -> 7432 B, PSP 2832 B free). Charger test: the Detail page goes, OK on a step shows a toast with the judged window (the reading form only when it agrees with the verdict); cursor summaries and dead footers gone. PD Spec: grouped Results with headings, a value toast replaces Detail. Charger results: every row toasts, NOTES rows, titles by vendor ("ANKER 100W N3"). Settings "Sweep depth" reads "Sweep resolution" (ids unchanged). Link, Cable, Sink: no raw ids (PDO index, PDOn chip, SVID hex, undecoded cable modes); SVIDs by name plus " +N", heads in sentence case ("Not read", "No chip", "No cable"). Saved cable rows name, VID:PID, Vendor, PD, Rating, Type, Speed; Twins drop Position and Mode rows; Spoof shows State only, the armed row keeps its amber ARMED pill; Diagnosis verdict is a toast; Resistance: excellent/good dim words, FAIR amber badge, POOR fail; Home role word "inline"/"sink"; Loop probe and Fast charge hints move into the action cell; explainer notes removed (setup hints and blocked reasons stay). Source band heads read sentence case too ("No charger", "Charger waiting", "Dual-role port", "Line in use", "Source asleep", "No PD"; `CC CROSSED` stays an alert word). Every dropped value stays in the shell (`k2_remote identity` request position and SVIDs, `emarker` VDOs and modes, `fc vooc` raw words, `emarker spoof status` counters, `twin show` position and modes, `emarker` saved-cable get); the web shows the contract PDO position, identity SVIDs, cable SVID mode words and the VOOC 0x82 word, but has no Twins page (twin position/modes are shell only) and fetches the spoof status without a counters view. Renders: `runs/k2-pages/sheets/` (before/after). Validate on the K2: (a) charger test Results: OK on a pass and a fail step shows the toast, no Detail page; (b) PD Spec Results groups and the value toast; (c) Charger results: each Steps row toasts, NOTES rows, title by vendor; (d) Link/Cable/Sink with a PD charger and an e-marked cable: no hex ids, SVID names; (e) Saved cable detail rows; (f) Spoof armed, Diagnosis verdict toast, Resistance words; (g) Home role word "inline"/"sink" fits in all rotations; Loop probe and Fast charge hints in the action cell; Twins details (no Position/Mode rows); Settings row reads "Sweep resolution"; Source band heads in sentence case; (h) heartbeat `stack_free` after a charger test and PD Spec run. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: verified (c) `XIAOMI 100W N2` vendor title, `NOTES` (`Handover clean`), `OK` step toast (`"3.4-5.5V 3A, 5.5-11V 4A"`, `cards-step-toast.png`), and (g) Settings `"Sweep resolution"` (`settings.png`), Home role word + PC-link icon (`home.png`). Remaining items (a, b, d, e, f, h) not tested in this pass (no inline charger/e-marked cable/saved cables).
- **Firmware data for the rich web view** (2026-11-29, `k2/fw-data`, 84eed514; host tests, pytest, node tests and ARM build only, **not HW verified**; text +876 B, bss +12 B). (1) TransCap triggers at every PD hold start (charger test fixed steps via `Env::hold_begin`, Deep rows via `prog_begin`, PD Spec fixed steps and walks) and keeps the last frozen capture until the next arm; PPS/AVS walks overwrite it (accepted). Judging is unchanged; a fail after the hold-start freeze sets tag bit early, and the failed-step save keeps only the capture tagged with that step. A held unkept capture yields the overlay to sniff/net/drive. (2) 0x71 status 38 B: run id, step, seq, PDO position, set mV, owner/hold/early flags. (3) PD Spec remote blob ends with the charger fingerprint (FNV-1a u32), QR record unchanged. (4) GET_PDOS tail: PDP W, source (ext caps / derived / none), EPR PDP W, raw Source_Capabilities header. (5) CARDS op 7 Deep block in 48 B chunks. Decoders in `k2_remote.py`, `k2proto.js`, `pdspec_blob.py` accept old and new. Validate: a web live read mid-run keeps `max_gap_us` and heartbeat `stack_free` in range; each CT pass row leaves a frozen capture tagged with its step; a forced fail still saves (ops 6/7, at most 4); the SVOOC ceiling stage still runs; sniff starts over a held capture. **HW 2026-11-30** (1.3.0-689, 100 W power bank alone on the bottom port, medium run 31P 0F): verified: fixed steps 20/15/12/9 V and PPS 13/21 V each froze a capture tagged with run, step, position and mV (hold set, early clear); 0x71 polled every ~3 s through the run, `max_gap_us` 8-12 ms, 0 lost; PSP low 6288 B; GET_PDOS tail PDP 100 W derived; Reset & re-read (ACTION 8) Hard Reset, fresh Source_Caps (new header). Same again on a ZIMI 50W power bank (medium run 36P 1F; the fail is QC2 Class B 20 V, which the bank reaches via QC3 only): fixed and both PPS ranges froze tagged captures, `max_gap_us` 8-12 ms, 0 lost. Anker 100W (IQ3, 5 PDOs, no SCE): medium run 21P 0F, tagged captures on every hold step; the PD Spec capture stayed frozen until the charger test armed (kept until the next arm). Two PD Spec runs each failed one check on the 15 V -> 5 V down-step, by a hair: Fall time 327 ms (limit 310 ms), then PS_RDY early 5.271 V (limit 5.25 V). SVOOC ceiling verified on 1.3.0-699 (OnePlus 120W, USB-A to C cable, 14 pass, 0 fail, 25 skip · done): VOOC detected (ident 0xA8), ceiling 0x6D read (10.9 A asked), 120 W claimed, QC2/QC3 pass. The first plug orientation read D+/D- open at plug-in and every D+/D- unit skipped "lines open"; flipped, all ran (bottom port wear or a one-sided D pair; the "flip the plug" hint was right). OnePlus over C-to-C: 22P 0F, VOOC blocked by PD as known. Not verified: failed-step save (no PD hold step failed; the QC fail keeps no capture by design), sniff over a held capture.

- **One charger, several PDO lists: results tagged by list, START warns on a change** (2026-11-29, `k2/card-lists`, partly HW checked 2026-11-29 on 1.3.0-590 with the OnePlus 120W: an old untagged card adopted its tag on the next Light run (`list 68W Xiaomi 6 PDOs`, named OPPO 68W), a repeat run of the same list gave no warning and the same card (`same x2`), stack 6448 B free; (1)/(2) need a second load on the other port, not done: 76bb1c05 faec3662 08a98cb6 b9d19c05 17a12207 de861e2a a1667117 13552a21 f088e2cc c18e77b0 f58cf59e 00988675 50f55f32 94f9d6a7 9e48cc87 e6dc427b 410e92db 9de62d04 54f6182d 5f3b1a79 67132cda 548cd5e5 cc60ab3b a9ab0a50 6b9d7303 e71d9105; host tests and ARM build only, **not HW verified**). Before: a charger whose list shrank (a second device on the other port took power) was saved as a new card or overwrote the old result with lower limits. Now a card is a group of up to 3 entries (lists) sharing a stable charger id (VID:PID plus XID, never a weak chip-vendor VID alone, PDP not part of it); an entry is keyed by (clamped PDO set, cable class), currents clamped at 3 A so a cable alone does not split it, EPR/5 A, Xiaomi and OnePlus spoofs are their own entries; the 4th drops the oldest but never the lead (highest W, then 5 A, plain, OEM spoof, then newest; OEM spoof entries lead on W like any other) nor a staged run. The list row, its auto-name and T/S icons show the lead. A 14 + 4n byte sidecar `card_no|0xC000` in the same packed store carries the id, list and cable class (the 250 B card payload is unchanged); it is written later from the idle poll (card file at once, tag on a later poll; a power cut between the two leaves a card without a tag, a group of one that the next run of its list adopts). START (Charger test, remote, PD Spec) compares the caps against the card's last list for the same cable lane (plain and 5 A together; each OEM spoof its own, an empty OEM lane falls back to the plain list, currents clamped at 3 A) once they arrive and holds at a Warning stage naming the changed PDO with the most power (`20V 3A -> 20V 2.25A`) plus `+N` more. The charger is known by its id only (2026-11-30, k2/list-warn-id): START reads the id first when none is decoded, and with no id there is no warning (the PDO-set similarity of cc60ab3b is gone). OK (device) or a repeated START (remote, tools, web) goes on: `--any-list`, `kCtStartAnyList` / `kPdSpecFlagAnyList` (bit 2 of both start words, now BadArg, never reused) and the exit codes 7 / 8 for the list are gone; `ct_start.py`, `pd_spec.py`, `k2_remote` and the web print the warning text first (the web CT page continues without a dialog); PD Spec's status flag bit 2 (held at the warning) stays so tools can see it. Cards Notes shows a Lists fact (each list's W); `k2_remote cards list` lists every entry (LIST flags bit0; the web and older clients get one lead per charger) and `cards show` / `export` carry the tag (cards op 6). Delete removes only the shown list (`cards delete N`, the web, the device; the charger goes with its last list); the device confirm names the lists that stay. On `k2/ui-consistency2` the device delete moves into the opened card as an ActionCell: it acts on `nums_[idx_]`, the shown lead, like the long-BACK confirm here, so it is the same one-list delete; its confirm page needs the same "This list's results are lost / The charger keeps N other list(s)" lines (`rc::hw::group`) when merged. Size vs k2/integ feef9816: text 787760 -> 795316 (+7556), bss 110152 -> 111188 (+1036); static stack gate: main loop 7416 B, PSP 3104 B free after the worst path (unchanged); a first save of a charger is under 350 ms on the cost model, the tag under 300 ms. Validate on the K2: (1) save a charger, plug a second load on the other port, run again: one card, two lists in `cards list`, Notes shows both W, the row keeps the higher; (2) START with the changed list shows the warning, Cancel / BACK give Rd back, Start anyway runs, also on a fresh plug whose id is read at START; (3) `ct_start.py` and `pd_spec.py` print the warning and go on at a second START with no flag; (4) `cards show N` prints the List line; `cards delete N --confirm` of one list keeps the charger's other list; (5) heartbeat `stack_free` after a charger test with the deferred tag. Open: non-lead lists' results cannot be opened on the device or in the web; a charger that never gives its id gets no warning; an OEM spoof is compared only with its own last list, or the plain one when it has none.

- **UI consistency audit fixes** (2026-11-29, `k2/ui-consistency`, 2e580086..a8c98d1c; host tests and ARM build only, **not HW verified**; text +340 B, bss 0). From `runs/qa-ui-consistency/report.md` (build 1.3.0-498): (1) "top plug" is "top port" everywhere (guard refusal, topology word, k2_remote, ct_start, k2proto.js, k2.html, docs). (2) Cable and Sink "Reset & re-read" notes say what it does per tab; blocked Cable/Sink rows carry a dim lower-case tail word. (3) Black Box Link page leaves Up/Dn blank (no cursor). (4) One absent-value vocabulary on value rows: `n/a` and `no PD` replace `Unknown`, `?`, `No PD yet`, and the survey reason words read lower case (`not asked`, `no answer`, `not supported`...) (ID/Type-C/Speed/Length rows, e-marker vendor, USB link speed, Rp level, Home negotiated row, PD trigger vendor); dim row values on the Link page read lower case (`none`, `none seen`, `not present`, `no caps yet`); a vendor the table lacks shows the ids alone or `n/a` (`pd::vendor_known`, never "Unknown"); UI_SYSTEM 1.7 states it; heads (`None`, `No cable`, `Not read`) and Home's `Unknown source` unchanged. (5) Diag poll gap "3ms". (6) Charger test picker and Review count the same plan (`ct::planned_tests`): the charger's list when read, else a nominal source (5/9/12/15/20 V + two PPS), so "All tests N" equals Review's "run + skip" and both follow Depth; the picker's count cache also keys on a remote START's unit list (it went stale before). (7) Cable VDO Max VBUS 01b ("30 V" in the field) decodes as 20 V in the card facts, e-marker describe and the OnePlus labels (50 V only with SVDM 2.x). (8) k2_remote `page` names agree with the firmware; `cards get` format constants pinned. (9) Web: Test units use the kit square marker; WebUSB button hidden while connected (CSS already; pinned). (10) Waiting hint "VBUS up. Reading PD caps" names no port. PD Spec "white" PDP rows are notes (a finding below the revision it fails from, an inferred limit), not judged fails; a judged fail is solid red (pinned in `test_spec_text`). **Validate on a K2:** Cable and Sink tabs Reset & re-read (note, tail words on a blocked row); Source tab ID row with no identity reads `n/a`; Black Box Link page strip blank; charger test picker vs Review counts at Quick/Normal/Deep with a charger read and with none attached; OnePlus 120 W cable shows "20V 5A" not 30 V; Diag poll gap; Link page dim values and an ID row with no vendor name (`n/a`); picker counts after `ct_start.py --units`; web dashboard Test units boxes (WebHID session).

- **UI consistency round 2** (2026-11-29, `k2/ui-consistency2`, 9dcfba6a, aecf0940, 775af769, b945eea1, 4cf7b6c3, 0c2ef083, 9bc3cf3e; host tests, `make test`, gate-quick and ARM build only, **not HW verified**; text +712 B, bss +56 B). The user's decisions on the round-1 questions: (1) mastheads are the page's own name, shortened only when it does not fit (`rail_title.hpp`); (2) the place is "Sink" everywhere, "No sink" when empty; (3) counts are letters, S = skip ("34P 3F 9S", "T 6P 0F 3S  S 25P 2F 18S"); (5) Lines and Numbers are enterable with the entered chrome and a Back-only strip; (6) Black Box Rx/Tx rows: flow direction in `kFlow` with a glyph, the reverse dim; (7) Charger results BACK reads Back, Delete is an ActionCell page past the last row (OK arms, OK confirms). Not done: (4) the focused PD Spec row's full-name note (ResultGrid has no note slot; open question). Renders: `runs/ui-consistency2/png/{before,after}`. Validate on the K2: (a) every masthead reads the page name and fits in all four rotations; (b) Charger results: BACK leaves, Dn past the last row opens Delete, first OK shows CONFIRM with the draining bar, a second OK deletes, any other key disarms; (c) Lines and Numbers: OK in the ring enters, Back returns; (d) Black Box timeline: Rx rows green with the left arrow, Tx rows dim with the right arrow, event rows red; (e) counts read as letters on the card list note, PD Spec head, shell and web.

- **Docs for 1.4.0** (2026-11-29, k2/integ). README walkthrough and USER_GUIDE follow the page ring (Link slices, Tools rows, PD Spec, PD Limit overview, Charger results, Settings rows, USB Link WebUSB, browser dashboard); renders regenerated from the host dump drivers, tool pages from K2 screenshots, dashboard pictures from the simulated K2 of the web tests; stale images removed. Docs only.
- **Web dashboard mirrors the K2 ring** (2026-11-29, `k2/web-mirror`, d7a60f48, 5819d2fc; host node tests and headless Chrome layout check only, **not verified on hardware** or in a real WebHID session). `tools/web/k2.html` swaps the tab layout for the K2 rail: Home, Lines, Numbers, Graph, Ripple, Link (Charger, Cable, Sink), Tools, Battery, Log, K2, Settings, and the web-only Terminal. A live strip sits on every page, a not-connected screen on every route, place pages show Info and Actions side by side (stacked under 700 px), a MENU overlay opens the rail on a phone. Classic theme only. Renames: Device to K2, PD to PD Request, Spec check to PD Spec; Black Box and PD messages merged into Log; poll rate in Settings; the charger test starts only from Link > Charger > Actions > Test charger; Learn sits in the Cable page. Pages with no web support show a "not on web yet" marker (`#nw:Name`): PD Limit, Twins, Loop probe, PD Stress, Battery. New `tests/test_weblayout.mjs` (every route at 1280 and 420 px, connected and not, no overflow or overlap). k2.html gzip +4366 B, embedded only with `K2_NET=1` (default 0). Left: web wording of the refusal text (`CT_GUARD_REFUSAL`, "top plug") stays byte-equal to the firmware and the Python tools until those say "top port".
- **Shared report renderer, browser history, sharing** (2026-11-29, `k2/web-report`, f3a6a1b1, 4c477984, 14dc338a, 109130fa, d4892820, 34ebb847, af61b2a5 and the K2B tier fix; node tests and headless Chrome only, **not verified on hardware** or in a real WebHID session). `tools/web/k2report.js` draws every report for the dashboard and /r/ (PD Spec 48 checks with the one-line why, measured, window and place; card with steps, ranges, sweep error graphs, source lists; offers with flags, raw words, R3.2/R3.3 caps rules, PDP and fingerprint; compare of two runs, changed = moved > 5 % of the pass window). /r/ shows the QR tier, auto-saves every reading in IndexedDB (`tools/web/k2history.js`, by charger fingerprint, one history for /r/ and the dashboard) and has Copy text, Share link and a Paste box. Dashboard (`tools/web/k2dash.js`): the selected card's full report, the PD Spec page on the same renderer, offer details on Charger, new page Saved results (#history, opens offline), step curves on the Charger test page. Waits on `k2/fw-data`: the 0x71 status step tag (38 B; without it the page shows a hint), keep-until-next-arm, CARDS op 7 Deep block (sweep graphs on the dashboard; today in the QR only), the fingerprint in PSC3 (until then a PD Spec run is filed under the charger attached when the page reads it), GET_PDOS PDP/header. Validate on a K2: read a card and a PD Spec run, check Saved results files them under the charger; run a charger test with fw-data firmware and see one curve per fixed step, none for PPS walks; scan a QR on a phone, Copy, paste on the PC. k2.html gzip 147328 -> 225436 B.
- **Web report gaps closed** (2026-11-30, `k2/web-report2`, 74c6b5c7, 36004d90, 138d8c62, d65b5608, efc3ee51; node tests, a C++ golden and headless Chrome only, **not verified on hardware**). Card report: the ResultGrid "as the K2 draws them" from the stored steps (`CtGrid.layout`, avail 153, golden `tests/test_web_card_golden.cpp` -> `tests/fixtures/web_card_golden.json`, checked by `tests/test_webcard.mjs`) above the steps table, beside Notes (Handover, QC label + why, OPPO, SCP, Source lists, Xiaomi), on the dashboard and on /r/ (v2 link with steps). The JS and `tools/report_card.py` QC label now need the Samsung VID and read cable max mA at offset 172 (was max mV at 170). PD Spec page: live step curves from captures tagged PD Spec (fixed transitions; a pass only from its frozen hold capture), as thumbs in the tables and a Step curves section. /r/ says "tables did not load" when a shared file is missing. Web Test level picker reads Light, Medium, Deep (stored values unchanged). `K2Kit.specResultHtml` removed. The gate now prints failing test names before the log tail (the node flake did not reproduce in 6 loaded rounds). Not ported: ~~the card's OEM vendor fact line~~ (done on `k2/web-parity`), a grid for cards without stored steps. Validate on a K2: open a card with steps on the dashboard and its QR on a phone, compare the grid with the K2's card page; run PD Spec with capture-tag firmware and see one curve per fixed transition.
- **Web parity: the web is a superset of the K2** (2026-11-30, `k2/web-parity`, c04dafb7, 4cefd334, f061217a, ddaa9b88, 90a6494e; node tests, pytest against the Python decoders, a C++ golden and headless Chrome only, **not verified on hardware** or in a real WebHID session). Card names follow the K2 rule everywhere (`K2Card.title`: typed name, else vendor or VID:PID + PDP, then `N<no>`; `tests/test_card_title_js.py` against `report_card.title`). Card ResultGrid adds the OEM line (Lenovo, HP, Xiaomi; golden grids `lenovo_oem`, `xiaomi_oem`); notes use the K2's toast words (handover, OPPO). Step views (card, live CT table, curve boxes) show the judged window (`charger_test step_band`, golden `bands`), the reading, UFCS mode and Xiaomi before / after. Cable: spoof State, Asked/Replied counts, Cable (re-read each second while armed). New pages: **Twins** (`#twins`: list with the K2's notes, Details with the sink PDO grid, Position, SVID ids, Modes, prediction, USB lines; save as twin with the K2's confirm, rename, delete), **PD Limit** (`#pdlimit`: state, why, counters, the charger's and the sent lists, cut steppers for watts / Fixed V / Fixed A / PPS / SPR AVS, two-press ARM and OFF), **Battery** (`#battery`: run, totals, phases from the RAM run or the newest stored; start / end stay on the K2). k2proto gains TWIN, PD_LIMIT and BATTERY decoders (`tests/test_web_decoders_js.py`). Markers left: PD Stress, Loop probe (`K2_PDSTRESS` / `K2_LOOPPROBE` off by default). PD rev stays run-level (the live evidence and the card header), not per step. The keep-cut flag is shown, not edited. Not ported: the PD Limit badge forge (`limrows::forge`, the web shows the K2's sent list instead), Prove live, inline learn, the battery curve. k2.html gzip 233598 -> 247518 B. Validate on a K2: open Twins with a charger attached and compare the notes and Details with the K2; arm a 27 W limit from the web with a phone inline and see the sent list; read a battery run.
- **Web dashboard page bodies follow the lab** (2026-11-29, `k2/web-port`, 7287da6a, af30c00e, c9872d69; node tests and headless Chrome only, **not verified on hardware** or in a real WebHID session). Home (power hero, contract bar, V/A, info cells, trend with window picker, Contract / Offers / Lines / Session), Link slices, Charger / Cable / Sink Info and Actions, Tools list with detail and last-run tally, Log findings, K2 Info, Actions and memory bars, Settings (Display written through POWER; Test level and Sweep depth read only), Lines, Numbers, Graph (SVG trends), Ripple, Terminal. Every value from a remote reply; reboot and DFU are armed actions. Missing for Settings: ~~a persisted Test level / Sweep depth write and the other rows~~ done on `k2/settings-remote` (below). k2.html gzip 136233 -> 147336 B.
- **Settings from the web and k2_remote** (2026-11-29, `k2/settings-remote`, 69321856, 4c688d7c, 9b83928e, d85a9596; host tests, node tests and headless Chrome; **partly verified on hardware** 2026-11-29 on 1.3.0-633-7594535e, inline power bank -> laptop 20 V: `settings set test_level Deep` shows Deep on the K2 Settings page and survives `reboot`; `settings set usb_link Drive` without --confirm is refused and the mode stays HID+WebUSB. Not checked: Reset & re-read (inline Hard Reset, needs a charger alone), a confirmed USB Link change and replug, the web page in a real WebHID session). Remote 0x38 SETTINGS reads every Settings row and writes one by id through the Settings page's own setters and store (`src/ui/settings_set.cpp`, table `k2/ui/settings_wire.hpp`); a USB Link mode without the request's transport needs the confirm flag; writes answer Busy while a test or tool owns the ports; an open Settings / USB Link page re-reads. ACTION 8 link-reset = Reset & re-read. `k2_remote.py settings [get KEY | set KEY VALUE [--confirm]]`, k2proto `settings/settingsSet/linkReset/bootInfo`; `tests/test_settings_table.py` holds firmware, Python and JS tables equal. Web Settings: every row live with a picker, USB Link two-press, System state and Boot info readouts; Reset & re-read two-press on Charger, Cable, Sink. Text +1596 B, bss 0. Validate on K2: `settings` reads the K2's rows; `settings set test_level Deep` shows on the K2's Settings page and survives a reboot; `settings set usb_link WebUSB` over HID answers need-confirm, with `--confirm` stores it (replug); web USB Link two-press; Reset & re-read on a live charger (Hard Reset, caps re-read) and self-powered (refused).

- **Wake / attach consistency pass: one detach rule, one START wait** (the Rd-off gaps below are superseded by k2/wake-detach, 2026-11-29, `k2/wake-unify`, 5e30c4ca, f4564500, 77cfc809; host tests and ARM build only, **not HW verified**; text -112 B, bss +8 B). `pd::DarkWait` (src/pd/pd_ccmode.cpp) is the VBUS-dark detach rule (hold 300 ms, 10 s max, 1.5 s once a source never let go) that the charger test and the twin each had a copy of; `pd::StartWait` is the START's VBUS wait + 20 ms attach scan + single retry (Rd off, `RdGap`, Rd on) that the charger test and PD Spec each had a copy of; `pd::start_vbus_wait_ms` is the one 5 s / 10 s wait length. Same constants, same call order, same logs; the screens read the same values. One change a user could notice: the twin now treats a source as "never lets go" when VBUS never dipped (as the charger test does) instead of "not dark for 300 ms at the give-up", so a source that dips for under 300 ms keeps the long 10 s wait. Left as they are, on purpose (the first two superseded by k2/wake-gap: one 1500 ms gap, real Rd-off): the warm START's Ra blink (a real Rd-off gap would brown out a K2 that lives on the source it detaches: self-hold `ra_set`), `kRdOffGapMs` 1000 (caller-timed START gap) vs `kRdHoldMs` 1500 (`cc_detach`'s scanner hold-off, driver-owned), CT planned re-attach 30 ms, lab op 8 user gap, the VBUS thresholds 800 / 1000 / 3000 / 4500 (each a different question). Inline guard: every Rd-presenting wake (`unit_attach`, `rd_for_run`, `reread_start`) ends in `set_rd_for_run`, test_fusb302_scan pins it. Check on K2: a charger-test run through two units on a PD charger and on an always-on A-port (detach waits as before: dark hold, then 1.5 s), twin run on the same, PD Spec START that times out (retry 1 s Rd-off, then the second wait) and the Xiaomi bank warm START (blink, wake, cable).

- **FUSB302 extras: VCONN alarms, error IRQs, faster bus** (2026-11-28, `k2/fusb-extras`, 0db2122e; host tests and ARM build only, **not HW verified**). (1) 3f2a2110: the chip's VCONN switch trip (I_OCP_TEMP, STATUS1 OCP / OVRTEMP) opens VCONN, stops the cable read and files the reason (`last_cable_read().fault`, `vconn_fault()`); I_COLLISION, I_ALERT, I_RETRYFAIL, RX_FULL and TX timeouts are counted (`pd::fusberr`, `error_counts()`), GET_STATE part 2 bytes 29..46 (`k2_remote state` `pd_errors`, `vconn_fault`, `i2c`). (2) The FUSB302 bus runs at 1 MHz fast-mode-plus timing: `include/k2/drivers/i2c_timing.hpp` derives one half-bit delay (a DWT cycle-counter wait, 151 core cycles at 240 MHz) from the datasheet Table 14 limits and proves it with static_asserts (`test_i2c_timing`); the old loop was about 350 kHz, the new bus about 700 kHz (not 1 MHz: one symmetric delay, and the bus is 2 x delay + line writes a bit). (3) Fallback: `fusb302::bus_check()` (first thing in `self_power_early()`, and in `init()`) reads DEVICE_ID twice and writes and reads back 0xAA / 0x55 in MASK (restored); a NAK or mismatch drops the bus to the old timing with one `[FUSB302] I2C fast timing failed` line (`test_fusb302_scan`). A chip that fails at both timings is left Fast (not a timing fault). (4) Heartbeat line `[FUSB] bus=fast nack= stretch= coll= alert= rxfull= retryfail= txto= ocp= temp=`; GET_STATE part 2 grows to 48 bytes (`i2c.speed`: unchecked / fast / slow). Size: text +476 B, bss +4 B. Verify (hardware, coordinator): the boot log has no `I2C fast timing failed`; `k2_remote state` shows `i2c.speed: fast`; 100 Source_Capabilities re-reads and a cable Identify on the UGREEN and the Anker IQ4 chargers with `i2c.nacks` and `i2c.stretch_timeouts` staying 0 (rise time depends on the board's pull-ups and is not provable from clock constants; if a count climbs, the bus needs the slow timing or a slower fast value); a shorted or heavy cable on VCONN shows the OCP line. Open: a separate low and high delay would reach about 950 kHz (the high phase needs only 260 ns). 2026-11-28 `k2/i2c-nak-retry`: a NAK of the address or register byte on this bus is retried once after tBUF (Table 14); `nacks` counts the first NAK, new `nack_fail` (GET_STATE part 2 bytes 48..49, heartbeat `nackfail=`) the ones the retry did not save; data-phase NAKs are not retried. Host tests and ARM build only, **not HW verified** (a `nacks` > `nack_fail` after a long PD run shows saved operations).

- **EPR Enter Failed reasons: one decoder** (2026-11-28, `k2/tidy-140`): Diag, the charger test (Results, Detail, cards, logs) and the tool mirrors (`report_card.py`, `k2_remote.py`, `k2proto.js`, `k2.html`, `card.js`) print `pd::epr_fail_name` in Diag's wording ("cable not EPR capable", ...; shortened 2026-11-28 on `k2/results-sweep` to fit the Detail Reason row's 21 font-12 cells: "no VCONN from source", "no EPR bit in RDO", "source busy, retry", "no EPR bit in PDO", static_assert `kEprFailNameCells`); the charger test drops its "EPR: ..." / "EPR offered; entry: ..." variants (the row already says EPR; data 6/7 read "invalid reason"). Text -236 B vs k2/integ 4ab4b977. Host-tested (`test_pd_sink`, `test_charger_test`, `test_pd_diag`, `test_report_card`, pytest, node), not HW verified. Verify: an EPR charger refusing entry (non-EPR cable), Results/Detail and Diag read the same words.

- **Running: no `?A max` placeholder** (2026-11-28, `k2/tidy-140`): a step with no announced limit (UFCS / FCP / vendor 5 V baseline, any non-PD hold) leaves the limit cell blank; `put_limit` emits nothing for `None`. Host-tested (`test_run_view`, `test_ui_charger_test` pixel check over a Deep run, renders in 4 rotations `runs/tidy-140/png`), not HW verified. Verify: a Deep run, the FCP / UFCS 5 V hold shows only the phase word.

- **Diag copy pass** (2026-11-28, `k2/diag-polish`, 315f53c6 + follow-up): every Diag finding line (screen label + note, full title + note, Home word, verdicts) reworded: PD spec names kept, counts "3x", one word per thing ("missed" = the K2 did not see it: "Contract missed", "Messages missed"), EPR Enter Failed reasons decoded (USB PD R3.2 6.4.9 Table 6.28, own wording) instead of "reason N"; swap labels "PR_Swap refused" etc., "Frames dropped" (was "Garbled frames"), "Cable limit 3A", "USB mode refused". Before/after table in `runs/diag-polish/table.md`. Text -80 B vs 469862b5. `k2_remote` diagnose "power" name follows: "contract missed". Host-tested (`test_pd_diag`, `test_ui_diagnosis`, `test_ui_no_truncation`, `test_pd_trace_diagnose.py`), not HW verified. Verify: Diag page and Home word with any finding in rot 0/1; `k2_remote diagnose` lines.

- **Diag: no Pinned on PPS/AVS** (2026-11-28, `k2/diag-pps-pin`): "Pinned at limit" fired for a OnePlus 15 on PPS 8.58 V 4 A drawing 3.85-4.0 A (current-limit mode, normal). Pinned time now counts only on fixed/variable/battery contracts, each contract by its own type (`src/pd/diag.cpp`); OverDraw/OverSustained unchanged. Host-tested (`test_pd_diag`), not HW verified. Verify: OnePlus 15 on PPS for 20 s+, Diag shows no Pinned.
- **Tools > PD Spec: its own tool, off the Deep preset** (`k2/pdspec-tool` on k2/integ 143c5f13, 52816df8 0ac9ffe3 33b9fb92 b26a6627 b86578a9
  d7382559 b232701e 412f08fa 09d8bde1 + docs, 2026-11-28; host tests (default and `HOST_K2_SPECROWS=1`) and ARM build only, **not HW verified**).
  The 41 checks (Caps 5, Fixed 9, PPS 10, AVS 7, Timeout 2, Reset 8; `specsec::kToolOrder`) run from Tools > PD Spec: Review, Waiting,
  Running, Results (one row per check), Detail; BACK reads Stop while it waits or runs. A Done run's results go on the charger's card as
  their own "PD SPEC" section (card header lines CHARGER TEST / PD SPEC, list tail T / S / T+S) and show in Charger results; a charger with no card
  gets one. Deep no longer runs a spec stage (`State::Spec`, its Running rows, grid section, journal spec records and the
  `0x0B` spec forms 6 / 7 / 9 / 11, and 8 under SPECROWS, which now answer total 0); remote 0x5A and the `k2_remote` spec commands read the tool.
  A self-powered K2 is refused (`StartResult::SelfPowered`). Also 52816df8: an optional fixed voltage fails from a reported R3.2. Text / data / bss vs
  143c5f13: 775344 / 4 / 110476 before, 775172 / 4 / 109460 after (text -172 B, bss -1016 B; peak +10976 B at the card-section commit d7382559, paid back by the stage's removal in b232701e / 412f08fa).
  Packed-text bug found by the renders (a cell cut K2_P text at its packed length: "Fixed st"), fixed in 09d8bde1 with a pixel test. Renders:
  runs/pdspec-tool/png/ (`pdspec_*_r0..3`, `cards_spec_*`, `sheet_portrait.png`, `sheet_landscape.png`). Provisional picks (user reviews):
  R3.3 rules in Caps, Lab family names, no Families page, grouping B (no Steps stage), min / elapsed / max for the keep-alive and reset
  rows, Notes as Noted cells. Follow-ups: engine leftovers for gc-sections (done in `k2/ct-spec-cleanup`: `judge_test_move`, cover sweep, journal spec
  encoders, `build_with_spec` and its test cases; kept: `kOptEprAvs`), `ShareRecord::kBuffer` could shrink, per-check detail and a Caps / group sub-screen, the Running ladder for the tool, CC / D+ cells on
  Waiting, a Pending / Unverified count. Check on K2: Tools > PD Spec on the UGREEN X865 (`pd attach` first): Review, START twice, Waiting shows VBUS
  and the checklist, Running ends at 5 V with no reboot, Results 41 rows, a row opens Detail; Charger results lists the card with the S tail and
  a PD SPEC section; a Deep charger test on the same charger has no spec stage; a self-powered K2 reads START dim; heartbeat `stack_free`
  during Running (unverified).
  Cleanup `k2/ct-spec-cleanup` (eb580505, eafa7cc4, 8057e39d, host tests only, no behaviour change): the retired spec stage's journal encoders,
  spec_section time helpers, engine cover chain and `judge_test_move` are deleted; old cards, remote 0x0B forms and the host decoders still read.
  Text -352 B, bss -8 B (777480 / 4 / 109492 to 777128 / 4 / 109484).
- **PD spec: 3 A cable ceiling on the EPR 5 A wants** (`k2/pdspec-cable3a`, host tests and ARM build only, **not HW verified**). A 100 W
  source whose every offer is 3 A, on a cable with no 5 A e-marker, no longer fails `pdp_epr` `20V fixed want 5A` (USB PD R3.2 3.2.2 item
  2a, 3.2.3 item 4a: Present PDP 60 W on a 3 A cable); a 5 A e-marker brings it back. `9V Prog barred` stays (Table 3.4 on the Max PDP).
  The PDO order's "at" names the heard revision on a pass too (Python, web, site viewer; not the on-device detail). The EPR list of the
  desk charger was not captured: if it lists a 28 V above 3 A the ceiling still holds (SPR part only). Open: whether the 9 V Prog bar should
  stay a fail on a Managed port. Check on K2: the Baseus 140 W on an e-marker-less cable: `pdp_epr` passes, `pdp_pps` keeps the 9 V Prog fail.
- **PD Spec engine, rules and result format for 1.4.0** (`k2/pdspec-rules`: ce70df5f, b62ae39d, dfe6abd8, ebf5dcb1, b59ddd7d; host tests (default and `HOST_K2_SPECROWS=1`),
  host tools, web node tests and ARM build only, **not HW verified**). SCE is final ("no SCE": the PDP rules skip on a PD 3 source, PD 2.0 on the PDOs); out-of-spec
  good-to-have offers are notes, counted apart; the presented cable is an input (off, 3 A, 5 A, EPR 50V 5A default, vendor spoofs; an offer over a 3 A / no e-marker
  cable fails, an EPR flag behind one is a note); an EPR-flagged source behind an EPR cable is asked EPR_Get_Source_Cap and `pdp_epr` judged on the real list; the EPR AVS
  walk is its own family; a family mask (R2.0..R3.3 caps, Fixed, PPS, AVS, EPR AVS, Timeouts, Hard Reset) is an engine input; a self-powered K2 skips the VBUS-cutting checks
  ("self-powered"). Result: `PSC3` blob, tool wire v2, 48 checks in 7 groups; `PSC1`/`PSC2`/wire v1 and old cards still decode (gold fixtures
  `tests/fixtures/pdspec/`). The result shares through the Share view's K2 data frame (type 9 PDS, Long OK on Results, 1-2 parts, LZ4 when it saves a
  quarter). The one-code link form (kind `s` / `S`, results page `docs/site/r/pdspec.js`) follows in `k2/pdspec-share` (below); the share buffer is 659 B, so only
  an all-wide synthetic run (827 B) says "Too big to share"; `k2_qr.py`, `k2_remote pd-spec`, `pd_spec.py` and the web
  decoder show the per-family summary (counts, worst, penalty, notes, revision, cable). Not done here: the device UI for family / cable pick and the family
  summary (a later branch; today's pages start every family on the EPR cable), warm-start cable arming (`k2/pdspec-share`, below). Check on K2: Tools > PD Spec on the
  UGREEN X865 (`pd attach` first), Long OK on Results opens the share; `k2_remote pd-spec start --confirm --cable 3a` fails an offer over 3 A.
- **PD Spec share link, held-OK "Share" hint, warm-start cable** (`k2/pdspec-share`: 19c46cd1, ad01411d, 17cd8f28; host tests and ARM build only, **not HW verified**).
  (1) The PD Spec result also shares as one code: kind `s` / `S` (LZ4), `docs/site/r/pdspec.js` on the results page; the data frame (K2:PDS1) stays and OK in the Share view switches to it.
  (2) Results strip: while OK is held its slot reads "Share" (kit-wide: any slot whose long word is Share, `held_label`), Long OK opens the share, short OK still opens Detail; the charger-test
  Detail long-OK uses the same hint. (3) A tool START on an attached source with a spoof picked (EPR, 5 A, a vendor identity) re-attaches through the Ra mode and the same Rd and wait as a cold
  one, so the charger reads the presented cable fresh and the result records it; Off / 3 A, a refused Ra mode and a charger-powered K2 keep the old start. Renders: runs/pdspec-share/png/.
  Check on K2: Tools > PD Spec on a charger already attached (`pd attach`), pick EPR, START: the screen goes Waiting, the run starts, the result card shows the cable; hold OK on Results and read "Share".
- **PD Spec hardware fixes** (`k2/pdspec-hwfix`: 7fe65936 1174ed29 78bea90a 0d10be48 8f8c46c4; host tests and ARM build only, **not HW verified**; Xiaomi 55 W bank, 1.3.0-435).
  (1) `pd-spec start --cable epr|vendor:N` with a real e-marked cable on the bottom port was refused "no PD source" (the Ra mode detached the source): a START that cannot present the spoof now
  runs with the cable rules off, records cable id 6 "refused" (the physical cable's e-marker current and voltage, else 3 A / 20 V) and logs why. (2) Remote START = device START (`start_waiting`:
  Ra re-attach, caps wait); status bit 1 reads "waiting". (3) A run's end, an unplug included, frees the forced attach line and its Ra claim (the sink kept no contract after a replug until a
  reboot): test_unplug_mid_run_frees_the_line. (4) `pd-spec result` with no result prints one line. (5) Host summary groups: Fixed steps, PPS walk, AVS walk, Timeouts, Hard Reset, EPR AVS walk
  (the K2 labels stay short). Open: the caps cells stay one group, not split R2.0 / R3.0 / R3.1 / R3.2 / R3.3 (how a check's words, the PDO order and the penalty map to a revision is undecided).
  Not reproduced: the warm `--cable vendor:2` run that stopped "VBUS over the limit" before the Hard Reset family (full-run host test with a vendor pick passes); an overvoltage stop now logs
  `[PDSPEC] overV site= ph= vbus= limit= cable=` to name the guard. Check on K2: Xiaomi 55 W bank, `pd-spec start --confirm --cable vendor:2` warm on the top port and `--cable epr` with the real
  EPR cable on the bottom port; replug after an unplug mid-run and read a contract without a reboot.
- **PD Spec: share record fails, card identity** (`k2/pdspec-record`: 2f10420f 35f4b00d; host tests and ARM build only, **not HW verified**; Xiaomi 55 W bank, 1.3.0-442; text +220 B, bss +48 B vs 613020be).
  (1) The share record kept a check's fails in a u8: 624 fails read 255 and the decoded penalty / score came out short. Record ver 3 carries them as LEB128 from the engine's u16 (`docs/QR_SHARE.md`;
  ver 1 / 2 still decode; `pdspec_blob.py`, `k2proto.js`, the dashboard). The card's stored wire stays ver 2 (u8-saturated), so the Cards page and Detail still show 255 at most.
  (2) The first run made "(unnamed) 0000:0000 45 W" beside the charger test's "ZIMI 50W": the identity was read at the save, after the run's resets (VDM / SCEDB info gone) and with PDO0's DRD bit
  moved (the bank lists it both ways: fp 92BFCF7E without flags, 47FED6E8 with only DRD). Now the run takes the identity at START (vendor added once heard), `Identity::fp_alt` (DRD toggled)
  lets `Store::put_spec` join the card by either fingerprint, and a charger with no card gets one named like a charger-test card. Later runs replace the section on the card (store test; `runs`
  is not bumped by a section). The section survives a store reboot (`test_report_card_store` reboot checks) and the Cards page reads it (`test_ui_cards` spec page); the PD Spec page itself still starts empty ("Charger none yet", no result) after a restart. The bank's old "(unnamed)" card 5 stays on the device and is looked up first when a run starts on the no-flag list: delete it before the check. (2b, "later runs do not update a card", was not reproduced: a section carries no run counter, so runs=1 proves nothing.)
  Open: the charger test and `fingerprint()` still see the two DRD forms as two chargers (a Deep run on the other form makes a second card; closed by `k2/pdspec-caps`, below); PD Spec page showing the last card result (same).
  Check on K2: Xiaomi 55 W bank, delete the "(unnamed)" card, with a ZIMI card from the charger test: a PD Spec run adds its section to that card (Cards list tail T+S, no new card); `pd-spec result` penalty and score equal the screen's.
- **PD Spec: warm START and a source that stays dark after the Ra blink** (`k2/pdspec-wake`; the CC-cycle wake (1) is replaced by `k2/pdspec-wake2` below, its give-up cleanup (2) stays, host tests and ARM build only, **not HW verified**; Xiaomi 55 W bank, 1.3.0-455). The warm
  re-attach (Ra mode on an attached source) switched the bank's output off and the wait ended "no PD source" (CC1 1338 mV, CC2 1353 mV, VBUS 4 mV); a plain `pd attach` (Rd, no Ra) woke it at once.
  Done: (1) the wait tries one wake, `kStartWakeAfterMs` = 1500 after the blink while VBUS is down and no caps are in: `Ui::wake_source(true)` (the run owner's seam: no survey, no re-read) =
  the CC cycle (~200 ms in the main loop), Ra and spoof armed through it. **Whether that wakes the bank is unknown**: the host stub wakes on it by construction, and the existing 1 s Rd-off retry
  (Ra kept) did not wake it. (2) A warm wait that gives up or gets BACK with the source still dark leaves the K2 as `pd attach` does (`unit_attach(false)`: one plain Rd, no Ra, forced line and
  spoof freed), so the bank comes back instead of both CCs sitting at its Rp (test_fusb302_scan: the end state on the fake chip). A cold wait is unchanged; wait lengths are the charger test's.
  Tests: test_ui_pdspec_session (dark until woken, deaf source gives up and is re-attached, BACK while dark, cold wait has no wake). Check on K2: bank awake on the top port, `pd-spec start --confirm
  --cable vendor:2`: Waiting, then the run (result cable id 5) or "no PD source" with the bank alive afterwards; read `[PDSPEC] source dark` / `source left dark` in the log.
- **PD Spec: warm wake = plain wake, then Ra** (`k2/pdspec-wake2`, host tests and ARM build only, **not HW verified**; Xiaomi 55 W bank, 1.3.0-463-5fa84dcf; flash +548 B, bss 0). Hardware: after the Ra blink the bank
  is fully off; the CC-cycle wake with Ra armed and a plain Rd right after did not wake it, a `pd attach` after a gap did. Now (replaces the `k2/pdspec-wake` CC-cycle wake; its give-up cleanup stays):
  (1) the dark source is woken as `pd attach` does: Ra off, Rd off for `kStartWakeGapMs` = 1000, then a plain Rd (`[PDSPEC] wake plain`); (2) once the 5 V contract is back the Ra mode is armed
  on the attached source without a detach (`fusb302::ra_set_attached()`: CC2 only, own hold only; `emkra::check_attached`, `Refuse::Line` "Ra refused: source on CC1") and a Hard Reset sent
  (`ra rearm`, `hr for cable`), so the source re-discovers the cable with SOP' Discover Identity; (3) a SOP' request inside `kStartCableReadMs` = 4000 = `cable read ok`, the wait goes on; none = `cable
  not read`: the run starts with the cable rules off and the cable recorded as refused (id 6). Open: the Hard Reset may darken the bank again (then the give-up cleanup re-attaches it); a CC1 attach
  is refused by the Ra rule. Tests: test_ui_pdspec_session, test_emk_ra, test_fusb302_scan (`ra_set_attached` on the fake chip). Check on K2: bank awake on the top port, `pd-spec start --confirm --cable vendor:2`:
  log `wake plain` / `ra rearm` / `hr for cable` / `cable read ok|not read`, result cable id 5 or 6.
- **PD Spec: caps by revision, one card per charger, true fail counts, "Last result"** (`k2/pdspec-caps`: 1cbbdcdf 8daf7643 fcfa1b62 2a4fc9b4; host tests (`make test`) and ARM build only, **not HW verified**; text +1520 B, bss +396 B (page arena 6984 to 7376 B for Tools > PD Spec > Cards) vs e942f2b8).
  (1) Caps findings read as Caps R2.0 / R3.0 / R3.1 / R3.2 / R3.3 plus "Caps order" in the engine, summaries, Detail, the web page and the QR record decoders (`docs/PD_SPEC_CHECK.md`; `tests/fixtures/pdspec/caps_families.tsv` locks engine, Python and JS).
  (2) The charger test joins a card by `Identity::fp_alt` too (DRD toggled), and both forms are cards: closes the "two DRD forms, two cards" open point above.
  (3) Card wire v3: the PD SPEC section keeps the true fail counts (long counts past 255 and a store sequence); v1 / v2 cards still read. The Cards page and Detail show the real count.
  (4) Tools > PD Spec Review has a "Last result" row under START (tail: the card's name, else the note line): Plus focuses it, OK opens that card's PD SPEC section on the Cards page, BACK comes back. Absent while no card has a section; reachable after a restart. PD Spec runs still do not count in the card's runs or stamp. Share is not reachable from that pinned view (menu depth 3).
  Renders: `runs/pdspec-caps/png/last_result_sheet.png` (short and 20-character name, focused or not, 4 rotations). Check on K2: finish a PD Spec run, leave and reboot, Tools > PD Spec: the row names the charger; OK shows its section; BACK returns; delete the card and the row is gone; heartbeat `stack_free` on the Review page.
- **PD Spec: warm START when the source stays up through the Ra blink** (superseded by k2/wake-gap: the blink and `blink unseen` are gone; `k2/pdspec-wake3` e72be439, host tests and ARM build only, **not HW verified**; flash +252 B, bss +8). Hardware 2026-11-28 (1.3.0-466,
  Xiaomi 55 W bank, CC2, awake): VBUS never dropped, so no new caps and no SOP' request; the wait ended after 2 s "no PD source", then Rd off detached the bank and it slept. Now: (1) Ready with no caps after
  the blink and the spoof armed = `[PDSPEC] blink unseen`, the Ra stays on, `hr for cable` (one Hard Reset per START; the wake's own is separate), then the `cable read ok|not read` window as before;
  (2) a give-up with the source up (VBUS >= 4.5 V, a disturbed wait) = `give up: source up, Rd kept`: Ra and spoof off, the Rd stays, Get_Source_Cap asks the contract back; never an Rd-off ending (the
  dark case keeps the plain re-attach). Not done: skipping the blink when a contract exists (arm the Ra in place + Hard Reset; `ra_set_attached()` already does the arming): one more entry path; decide after
  the HW run of this one, since it uses the same Ra-armed Hard Reset. BACK (`wait_abort`) still ends with Rd off when the source is back (test_warm_wait_abort_gives_back). Check on K2: bank awake on the top port,
  `pd-spec start --confirm --cable vendor:2`: log `blink unseen` / `ra rearm` / `hr for cable` / `cable read ok|not read`, the bank stays awake, result cable id 5 or 6.
  HW 2026-11-28 (1.3.0-476-0f3341ac, Xiaomi 55 W bank, top port, awake): **partial**. `blink unseen` -> `hr for cable` -> caps back, bank stays awake, run completes (25/2/18, cable refused). The cable is still not read: after the Hard Reset the bank sent no SOP' Discover Identity (spoof 0 requests); it ran its Xiaomi SOP VDM handshake (cmd 1..10, `[MI] 0205 no-match`) instead, so no 5 A PPS. Open: the 5 A path on this bank likely needs the sink-side Xiaomi auth the charger test uses, not the SOP' spoof alone. Log: runs/pdspec-wake3-hw.
  HW 2026-11-28 UGREEN Nexode Air 65W (top port), `--cable epr`: the blink is **state dependent, not a regression**. Right after a finished run (1.3.0-479) the blink was seen and the cable read (5 A caps: PPS 4.5 A, 20 V 3.25 A). After a K2 boot + `pd attach` it is never seen on 479, 486 or 492 (A/B flashed): `blink unseen` -> Hard Reset goes out but VBUS stays 5.1 V, no caps at all, `cable not read`, give-up keeps Rd and still no caps until a K2 reboot + `pd attach`. FC reads APPLE 2.4A meanwhile (source fell back to non-PD?). Logs runs/pdspec-ugreen/epr-{capsguard,capsguard2,486,479}. Open: what the end of a run leaves that a boot attach does not (contract level, CC line, Detach family's re-attach).
- **One 1500 ms Rd-off gap; a warm START emulates a fresh plug** (the gap is now a real detach of the CC path, see k2/wake-detach; `k2/wake-gap` 54ab091a, 625556b0 and a test-only follow-up; driver tests pin that no Rd write falls inside the gap after `pd attach` and after a finished run; host tests and ARM build only, **not HW verified**). Evidence 2026-11-28/29: a fresh plug always reads the spoofed cable; after a K2 boot + `pd attach` the zero-length Rd-off (the old "blink") is never a detach, and the Ra-armed Hard Reset got no SOP' Discover Identity (UGREEN: Hard Reset out, VBUS stays 5.1 V, no caps until reboot; Xiaomi bank: caps back, no SOP'; OnePlus: no SOP'). Now: (1) `pd::kRdOffGapMs` = `kRdHoldMs` = 1500, one constant for the CC detach hold, the wait's retry, the plain wake, the dark give-up and the warm START (`pd_ccmode.hpp`). (2) PD Spec warm START (`start_waiting`, source up, K2 host-powered): spoof + Ra armed (the Ra detaches the source), `rd_for_run_pause`, the Rd really off for the gap (VBUS may drop), then Rd on and a 4 s window for the SOP' request (`[PDSPEC] warm start ...`, `warm gap over`, `cable asked` / `cable not asked`). The Ra-armed Hard Reset stays only as the fallback (one per START, then a second 4 s window, then the cable is refused); the plain wake stays for a source that stays dark. A source that never asks the cable now delays the run up to ~8 s before it is refused. The blink and its `blink unseen` branch are gone. A self-powered K2 never takes this path (no Rd-off). (3) Charger test: when the Ra mode just detached a live source (caps on a CC line, VBUS up, no pin, not bus-powered, Ra not already on; sampled before the run's release) `present_rd` holds the Rd off for the same gap through the same `StartWait::begin_gapped` (`[TEST] START: warm ...`, `Rd gap over`); a cold source keeps the immediate Rd. A START that lands inside a cancelled warm gap takes the Rd at once (cold path). Check on K2: (a) UGREEN Nexode Air 65 W and OnePlus 120 W, K2 boot + `pd attach`, then `pd-spec start --confirm --cable epr` / `--cable vendor:4`: log `warm start`, `warm gap over`, `cable asked`, result cable id = the spoofed one, 5 A caps; (b) Xiaomi bank awake, `--cable vendor:2`: same, no `ra rearm` needed (or the fallback fires once and the cable is read); (c) charger test with an identity on a live charger: `[TEST] START: warm` then `Rd gap over`, card shows the identity's limits; (d) cold charger START unchanged (Rd at once); (e) self-powered START: no Rd-off; (f) `debug detach` still holds the Rd off 1.5 s. Open: the source's reaction to the 4 s window is a guess (shorter window?); `kStartWakeAfterMs` (1500) now stacks on the gap.
- **Real detach for every Rd-off gap: the CC path opens, the scan stays out** (`k2/wake-detach` 320be3b6 and follow-ups; **HW verified 2026-11-29** on 1.3.0-590-37af11cd, OnePlus 120W top port: (a) Ra off, `debug detach`: VBUS 5.0 V -> 303 mV in the 1.5 s gap; (b) Ra armed, `cc-matrix 0` (switches open, PC13 high): VBUS -> 344 mV, so the switches decide; warm PD Spec START `--cable vendor:4` after `pd attach`: gap mid VBUS 354 mV, cable asked, run done, detach check 20 V -> 460 mV (runs/wake-detach-hw, runs/pdspec-oneplus/vendor4-warm-detach); UGREEN 2026-11-29 on 1.3.0-602-700603fd: charger-test warm START after `pd attach` ran (Deep 42 / 0 / 15, runs/regress-140/ugreen) and PD Spec `--cable epr` after `pd attach` finished with 20 V 3.25 A caps, Detach check path open at 20.08 V -> closed at 15 mV (runs/regress-140/ugreen-pdspec; the warm-start log lines were not captured); flash +736 B vs 4f9c480b (size_track diff, cc_open_begin +172; the two builds' config hashes differ), bss +12 B vs 4f9c480b). Evidence 2026-11-29 (OnePlus 120 W, top port, `runs/pdspec-oneplus/{warm-gap,ccmatrix-exp,vendor4,vendor4-fresh}`): the warm gap with only the Rd off kept Ra on CC1 (~327 mV) and VBUS never dropped; `debug cc-matrix 0` (PC13, PC14, PC15 all low) dropped VBUS to 345 mV within 250 ms, then the attach scan re-closed the switches ~250 ms later. **Root cause inferred, not proven**: `cc-matrix 0` changed three pins at once, so which one the source reacts to is untested (Ra on CC1 left connected is the suspect). Now: `detail::cc_open_begin / cc_open_close` (fusb302_cold.cpp) open PC13, PC14 and PC15 for a gap, `g_cc_open` keeps `cc_switches`, `pc13_write`, `vconn_sync`, `attach_scan`, the scan tick and the idle wake from re-closing it, and the close gives back Ra (PC13) first, then the chip's switches, then the caller's Rd. A driver safety expiry (the caller's gap + 500 ms) closes it if the UI never does (`[CC] path closed by the safety expiry`). Used by: `rd_for_run_pause` (PD Spec warm START, plain wake, retry and dark give-up; charger test warm START and retry), `cc_detach` (the scanner hold), `unit_detach` (closed by `unit_attach`), and the PD Spec detach check (`rd_gap_begin(kDetachMaxMs)` / `rd_gap_end`). The dark give-up (`reattach_if_dark`) was a lost Rd with Ra kept; now `rd_for_run_pause` first. Refused (the caller keeps its Rd-only behaviour, `[CC] detach gap: path kept ...`): a pinned or self-powered Rd (opening the path kills a K2 that lives on VBUS), a load inline, a loop host, a downstream K2. VBUS is logged at gap start (`warm start`, `dark give-up`, `[TEST] START: warm`), mid-gap (`gap mid`, `wake gap mid`, `dark gap mid`, `[TEST] START: gap mid`; `pd::RdGap::mid`) and end. Left as they were, on purpose: the charger test's planned re-attach (30 ms, Ra kept, the K2 dies on that VBUS by design and the comeback boot resumes) and lab op 8's user gap still use `rd_glitch_*`. A cable read (`read_emarker`, `cable_session`) inside a gap closes the path first (a read owns the line; test_emarker_read_inside_a_gap pinned the silent failure before the fix). `unit_detach` holds the path for `kDetachDarkMs` (10 s, the charger test's and the twin's longest dark wait) + 500 ms, then the driver gives back Ra and switches (no Rd) and the scan resumes; `unit_attach` closes it earlier. A pinned K2 keeps its path (tested, mutation-checked). A cable read with the Ra mode armed is refused before the close, so a gap stays open. `[CC] path open / closed` carry VBUS, so `cc_detach` and `unit_detach` log it at start and end too (no mid-gap line there). A tracker detach inside `rd_gap` (attached unit, no Ra) loads the idle Rd into the chip behind the open switches (invisible to the source) and closes nothing (tested). The warm gap's driver test runs unattached (the pause clears the attach, so no detach tracker runs in the gap). Not covered by a UI-level test: PD Spec's `rd_off` -> `rd_gap_begin` wiring (the stub engine run gets Stuck before the Detach family; the driver side is pinned in test_fusb302_scan). Check on K2: (a) discriminate first, OnePlus after `pd attach`: `debug cc-matrix` writes PC13 as `vconn || Ra mode` (bit0 is the VCONN rail, not PC13), so it cannot open PC13 while the Ra mode is armed. Run 1: Ra mode ARMED (`ra on`), `debug cc-matrix 0` = PC14 and PC15 low, PC13 stays high; VBUS within 250 ms. Dropped = the chip's switches are the detach and the Ra is irrelevant; held = the Ra on CC1 keeps the source attached. Run 2: Ra mode OFF, `debug cc-matrix 0` = all three low (the 2026-11-29 run: its boot line shows no Ra armed, so the Ra was probably not part of that drop either; the file does not prove it). The cell nobody has observed is Ra OFF, switches closed, Rd off (the old `debug detach` on 4f9c480b, or any Rd-only gap with the Ra mode off): the warm gap that held VBUS had the Ra ON and the cc-matrix run had it OFF, so the two runs differ in two variables. Run 3 (the missing cell): Ra mode off, `debug detach` (Rd off 1.5 s), VBUS within 250 ms: dropped = the Rd off is enough and the Ra on CC1 was what held the source; held = the switches are what the source reads. Reading the three runs together: Ra armed + switches open drops (run 1) -> the switches decide; Ra armed + switches open holds -> the Ra decides; arm the Ra with `k2_remote.py pd-reread --ra on --no-run` (clear with `--ra off`). The old line "the Rd-only gap is the known no-drop" holds only with the Ra on; (b) OnePlus 120 W and UGREEN Nexode Air 65 W after `pd attach`, then `pd-spec start --confirm --cable vendor:4` and `--cable epr`: `[CC] path open`, `gap mid: VBUS` well below 5 V, `path closed`, `warm gap over`, cable asked, 5 A caps; (c) a dark source after a BACK: `dark give-up`, `dark gap mid`, then the plain attach; (d) `debug detach` still 1.5 s with VBUS dropping; (e) PD Spec `detach` family run: `rd glitch: Rd off` followed by `[CC] path open`, VBUS to ~0 in the gap; (f) a self-powered K2: `path kept`, no reboot; (g) inline: nothing changes.
- **PD Spec caps wording** (k2/pdspec-needs): Fix/PPS PDP finding "max I want #" renamed "needs #" (e.g. "needs 2.25A"); wording only, old QR records decode with it. Not HW verified.
- **Charger results list icons** (k2/cards-tails): the list row drops the left marker and the "T+S" / "7P" tails for two icons at the right, T (charger test) then S (PD Spec): green pass, amber caution, red fail, grey never run; the focused row note reads "T: 5/0/0  S: 25/2/18" (pass/fail/skip, a caution counted as a pass). The repeat count / boot note is gone from the list (detail footer keeps it). Not HW verified.
- **PD Spec: one Rd-off gap, Xiaomi cable auth for every Xiaomi-VID spoof** (the gap is now 1500 ms, see k2/wake-gap; `k2/pdspec-auth` 91b0e144, 932bfe40, outcome-count fix on c3e4f8c3; host tests and ARM build only, **not HW verified**). (1) `pd::kRdOffGapMs` = 1000 and `pd::RdGap` (begin / arm / over / cancel) are the one spelling of the Rd-off gap before a re-attach: PD Spec's plain wake and retry, the charger test's retry, and now PD Spec's dark give-up and BACK-in-a-dark-wait (they re-attached with no gap; `dark_gap_poll` fires it from `poll()` on any page, and yields to a new owner, inline, caps, VBUS or a load). BACK with the source back still ends with Rd off. Left alone: `Ui::wake_source` / the twin's CC-cycle wake (a CC cycle, not an Rd-off). (2) The SOP' 0x27170104 cable-auth answer is gated on the presented VID 0x2717 (`emrec::vendor_id`), not on the built-in record, so a saved Xiaomi-VID clone answers too; one `[EMK] cable-auth vid=...` line per arm and `cable-auth outcome` at disarm. The charger test and PD Spec arm through the same `CableIdentityList::present`, so PD Spec never lacked an arming step: auth was not the difference between the runs. OnePlus has no known cable-auth protocol: none is invented (the arm line says "none for this vendor"). The answer itself is still inferred, not proven on a wire. Auth alone will not bring 5 A on the 55 W bank warm: after the Hard Reset it never sent SOP' Discover Identity (it asks only on a fresh attach). Open: use the plain wake (Rd off 1000 ms with Ra and spoof armed) for the warm START instead of blink + Hard Reset. Check on K2: bank awake on the top port, `pd-spec start --confirm --cable vendor:2`: `source left dark: plain Rd attach` about 1 s after the Rd-off, `[EMK] cable-auth vid=2717: armed`, any `[EMK] Mi cable-auth req=`, the outcome line.
- **PD Spec: never plan or judge from a corrupt Source_Capabilities; RX FIFO read only once the frame is whole** (`k2/pdspec-capsguard`, host tests and ARM build only, **not HW verified**). Evidence: UGREEN Nexode Air 65 W (VID 2FE6) EPR run 2026-11-28 (`runs/pdspec-ugreen/epr`): the first list decoded to a 0-2 V AVS, a 40.9 V fixed object in the SPR slots and 0 A, then a clean one arrived; the engine had planned from the first and judged every limit from live caps. Cause (probable, not proven): `service()` ran from the 1 ms fallback poll while a 6-7 object (31-35 byte, ~1.3-1.5 ms) frame was still arriving; RX_EMPTY clears with the first byte, so the read took a cut frame and left the remainder as a misaligned second frame. Not spoof-specific (the no-spoof run corrupts too); no brute-force CRC hypothesis fits it. Fix, in the driver: `rx_take()` (fusb302.cpp; used by `service()`, `rx_ack_peek()` and both cable-read loops) leaves a frame in the FIFO while STATUS0 CRC_CHK is clear (the chip's INT_N edge fires on it, so the next look is immediate; at most `kRxWaitMs` = 4 ms, a bad CRC never sets it), then checks every frame it reads against its own CRC-32 (`pd/pd_crc.hpp`, verified on three captured frames) and drops a failing one with the FIFO plus one `[PD] rx CRC bad, frame dropped` line (1st, 2nd, 4th ...) and an RxBad trace record; a frame that was bad on the wire got no GoodCRC and is retransmitted; one the chip accepted and the driver drops is not (the engines recover by their own timeouts). `[PD] rx frame good but CRC_CHK clear after 4 ms` would say the gate costs every frame 4 ms (CRC_CHK not behaving as the datasheet says). In PD Spec (`pd/caps_sane.hpp`, `pdspec::Engine`): `start()` refuses an impossible list (`StartResult::BadCaps`, "Bad source list: retry"), the run stops (`Stop::CapsChanged`) on a corrupt list or a changed one (the re-plan this entry first added was removed again by the settle window entry below). The EPR list (a store of its own: the SPR counter never moves for it) is checked with the same rules where it is first used (START, then when it arrives): a corrupt one refuses or stops the run. One `[PDSPEC] caps refused: <why> pdo=N` line at START (the later cases log `caps changed`, see the settle window entry). Xiaomi 55 W bank "VBUS over the limit" after the Hard Reset: probably the same shape (a 100 mV APDO gives an overvoltage limit of 1110 mV) but not reproduced, no `overV` line existed then; covered by a host test of a corrupt list after the keep-alive Hard Reset. Open: `finish()` / `release()` after a corrupt list still request PDO 1 from the live list (the sink's own guards apply). Check on K2: UGREEN Nexode Air 65 W and the Xiaomi 55 W bank, `pd-spec start --confirm --cable epr` and `--cable vendor:2`, several runs each: no `[PDSPEC] caps refused|changed` line on a clean run (`caps settle: 0 lists, 0 ms` is normal), no `rx CRC bad` line on a quiet line, no `CRC_CHK clear` line, Home/Diag RX-bad counter not rising, charger test, e-marker read and Identify unchanged, heartbeat `stack_free` unchanged.
- **PD Spec: settle window and list-change stop** (2026-11-29, `k2/pdspec-relist`, c08dcf40 + 53800923 + follow-ups, supersedes the re-plan and "restart once" parts of the capsguard entry above; host tests and ARM build only; **HW 2026-11-29** 1.3.0-602-700603fd, UGREEN `--cable epr` after `pd attach`: `caps settle: 1 lists, 307 ms`, AVS walk 7 pass, no list-change stop, 33 P / 4 F / 10 S score 181 (fails: PDO order AVS after PPS, R3.2 PPS per PDP needs 3.25 A, pps_ps_rdy 32.2 ms, pps_monotonic -16 mV; runs/regress-140/ugreen-pdspec); Hard Reset / Detach windows `0 lists`. Not checked: the mid-run swap, the Xiaomi bank). Evidence: UGREEN Nexode Air 65 W (`runs/pdspec-ugreen/{epr-replug,epr,off}`) sends 6 PDOs, then 7 (AVS added) about 390 ms after START, and again around the Detach re-attach. User decision 2026-11-28: give the charger time to send everything, act when it changed. `Ph::CapsWait` after START and after every Hard Reset or re-attach waits until the list has been unchanged for 1 s (cap 5 s; never settles = stop); lists inside it are normal and the plan and every judgement use the settled list. After it a valid list that differs from the run's stops the run (`Stop::CapsChanged`): a voltage or type change, a PDO added or removed, less current; more current alone continues (Xiaomi 5 -> 6 A). A corrupt list stops with the same wording and no new `Stop` value. The old re-plan path and its `plan_open_` bookkeeping are gone. A stopped run carries a 68-byte list-change trailer in its blob (PSC3 header byte 23; old list, new list, when, family and item), shown by `pd-spec result` and the web viewer; the card / QR record saves finished runs only, so it is untouched. Logs `[PDSPEC] caps settle: N lists, M ms` and `[PDSPEC] caps changed: <why> ...`. Check on K2: UGREEN Nexode Air 65 W, `pd-spec start --confirm --cable epr`, three runs: the settle line shows `1 lists, ~390 ms` (the 7-object list arrived inside the window), the run completes with AVS rows and no "source list changed"; the same after a Hard Reset and a Detach run unit; a run with the charger swapped to another PDO list mid-run (replug on the same port) ends "source list changed" and `pd-spec result` prints the run list and the new list. Xiaomi 55 W bank: no stop, one `caps settle` line per window. Clean chargers: `caps settle: 0 lists, 0 ms` and a run 1 s longer than before at each window.
- **Research docs: re-check decoded values (2026-11-28, user)**. `docs/agents/research/` notes carry values decoded by older, buggy decoders (e.g. oneplus-22d9.md read the OPPO cable VDO 0x80082A40 as 30 V; max VBUS 01b is deprecated = 20 V, so 20 V 5 A). Re-decode every raw value in them with the current decoders and fix the prose.
- **PD Spec: ask for the SCEDB, "no SCE" when unanswered** (`k2/pdspec-sce`, host tests and ARM build only, **not HW verified**). Same Xiaomi 100 W,
  two runs, two PDPs: run A read "PDP 100W, ext", run B (a cold-charger START, re-attach) "PDP 60W" and `pdp_pps` failed "9V Prog barred", `pdp_epr` skipped "no EPR".
  Cause: the rules only read what an earlier Get_Source_Cap_Extended left in `fusb302::ext()`; `reset_source()` wipes it on a reset or attach, the run owns the
  link (the auto read is blocked) and PD Spec never asked. Now `Ph::Sce` asks at stage start (before the order / Get_Revision decision) until heard, `kSceAttempts` = 3,
  `kSceMs` = 150 apart (R3.3 9.2.9.1.1, 7.31.2; a PD 2.0 list is not asked). Still unheard: the four caps rules read `no SCE` (flag bit 16, limit "PDP 60W, no SCE", lo
  0x200), every finding a note, never a verdict on the PDOs' smaller PDP; the skips are unchanged. The charger test's SCE reads are untouched (the Deep spec stage is gone,
  `PdSpecSession` is the engine's only user). Text +528 B, bss +0 vs 6f7ac0ec. Check on K2: (1) a cold-charger START on the Xiaomi 100 W reads "PDP 100W, ext" with
  one or two Get_Source_Cap_Extended on the capture; (2) the FUSB302 sends it with no TXSENT: the sink must stay Ready and not Soft Reset when it goes unanswered (a
  charger with no SCEDB sends Not_Supported: 3 asks, then "no SCE", so every PD 3 charger without a SCEDB now reads its four caps rules as notes); (3) `pdp_epr` "no EPR" after a re-attach is a separate gap (the EPR list is never asked here).
- **PD spec: PDO order check** (`k2/pdo-order`, 1ffc1225 on 7f4c1169, 2026-11-28; host tests and ARM build only, **not HW
  verified**; since `k2/pdspec-tool` the cell is check 1 of the tool's Caps group and the Deep stage that ran it is gone, so read "Deep run" below as Tools > PD Spec). New spec cell `pdo_order` (weight 3): the Source_Capabilities order of USB PD R3.2 6.4.1.1 / 6.5.18 (5 V first,
  type and voltage order, one AVS, no duplicates, the EPR layout). The SPR AVS listed after a PPS fails only when the source reports Revision
  3.2 or later; with 3.1 or no answer it is a note (grid "PDO ord", footer "note, R3.2 rule", detail "Note"). No RMDO from the run ->
  one Get_Revision before the stage's first family. Card format 15 (forms 29 / 30), journal section 115 B (old records load), rows
  file unchanged; tools, web and site decode it (`docs/PD_SPEC_CHECK.md` "PDO order", `docs/QR_SHARE.md` format 15). Renders:
  runs/pdo-order/png/pdo_order_*.png. Text +1812 B, bss +52 B vs 7f4c1169. Check on K2 (now Tools > PD Spec, the Deep stage is gone; the card section replaces the grid cell): a PD Spec run on the UGREEN X865 (PPS + SPR AVS): the "PDO
  ord" cell is Fail when its RMDO says 3.2 or later, else Note, or in order when its AVS comes first; at most one Get_Revision in
  the Black Box, before the first spec family; the card link and `ct_start.py` summary carry the cell; no Soft or Hard Reset after the Get_Revision
  (`source_reset`); heartbeat `stack_free` during the stage; a card and Last results saved before the flash still open.
- **PD spec: caps power rules** (`k2/pdo-order`, 00bcc98d + cfa1230e on 22454a4c, 2026-11-28; host tests and ARM build only, **not HW
  verified**; now in the tool's Caps group, no Deep stage). Four spec cells after the PDO order, weight 3 each, gated like it (fail from a reported R3.2, else a note):
  `pdp_fixed` (Table 3.1-3.3 fixed set per PDP), `pdp_avs` (SPR AVS beside 15 V, max 15 / 20 V, currents = the fixed PDOs'),
  `pdp_pps` (Table 3.4 Prog per PDP, RoundDown current, 5 A cable), `pdp_epr` (20 V 5 A at 100 W, a PPS source keeps 20 V fixed and
  Prog, EPR AVS PDP). PDP from the SCEDB when read, else the largest PDO (detail Limit "PDP 100W, ext" / "PDOs"). Grid "Fix PDP" /
  "AVS PDP" / "PPS PDP" / "EPR PDP", the cell names the finding and the want ("15-20V want 5A"), At "PDO 7". 32 cells: journal detail
  split into spd.rec + spx.rec (remote 0x0B [11]), card format 16 (form 31 + cell count; notes keep their place); old journals,
  cards and firmware still read. An optional fixed voltage (12 V) reads "12V optional", a note at every revision (user 2026-11-28; bit 8); a Table 3.1 voltage
  the PDP has no place for (20 V at <= 45 W) stays "20V not allowed", a fail on R3.2 (`docs/PD_SPEC_CHECK.md` "Caps power rules"). Host
  readings: 100 W GaN brick Fixed NOTE "12V optional" PDO 3, AVS FAIL "15-20V want 5A" PDO 7, PPS FAIL "9V Prog barred" PDO 6;
  UGREEN X865 PPS "9V Prog barred" PDO 5 (rest fit); Anker IQ3 PPS "15V Prog barred" PDO 5; 140 W EPR: Fixed NOTE "12V optional",
  PPS "9V Prog barred", EPR fits. Also: packstore `cut()` no longer indexes one past a full 1280 B image (host assert only). Renders:
  runs/pdo-order/png/caps_avs_*.png. Text +3044 B, bss +148 B vs 22454a4c. Check on K2 (now Tools > PD Spec): runs on the UGREEN X865 and the Anker
  IQ3: the four cells read as above (Note when the source says R3.1), the detail Limit names the PDP basis, `ct_start.py` summary and
  the card link carry the words; a card and a journal saved by 1.3.0-336 still open; heartbeat `stack_free` during the stage.
- **PD spec: USB PD R3.3 caps rules** (`k2/pd-r33`, c4e2bfc4 + b7d8c068 + b9d647ae on a46ce384, 2026-11-28; host tests and ARM build only, **not HW verified**).
  Caps words carry the first revision they fail on (`CapsWord::rev`; footer "PPS PDP: note, R3.3 rule", tools "(a fail from PD R3.3
  on)"). New `pdp_pps` bits: 4 "no SPR AVS" (R3.3 3.2.5.2 item 2: a fail from a reported R3.3 once the live caps came after the
  K2's SKEDB with the AVS bit, `pd::Sink::caps_after_skedb()`) and 8 "no AVS yet" (before that: the source may defer its AVS, 3.2.4
  item 3; a note). Below R3.3 the caps note stays. A PPS list without AVS asks the one Get_Revision. Relaxed on a reported R3.3: 9 V
  Prog at 45 W, Table 3.5 lower Progs (9 V above 45 W, 15 V at 60 W and up) not judged, PPS current on the Reported PDP too, 15 / 20 V
  fixed at a Present PDP of 15-27 W not judged, an EPR list with no EPR object in order. RMDO 3.3 decodes as "3.3" (pd_ext, card,
  remote, web were generic already). No card or journal format change (old ones load). Renders: runs/pd-r33/png/caps_pps_*.png.
  Text +668 B, bss +0 vs a46ce384 (+7596 / +264 vs 3fd323b9); 40300 B flash left. An EPR layout finding and a PPS list without AVS now send the one Get_Revision at stage start. Check on K2: a PD Spec run (was: a Deep run) on a PPS-only charger that reports R3.3 (none on
  the bench yet): "PPS PDP" reads "no SPR AVS" (fail) when it re-sent caps after the K2's SKEDB, "no AVS yet" otherwise; on an R3.2
  PPS-only charger the cell stays "fits PDP" and the caps note names the PPS-without-AVS mix; UGREEN X865 on R3.3 would no longer read
  "9V Prog barred".

- **Running: whole render = panel, ladder rezoom diff** (`k2/running-exact`, 560d3bcc..c0e6a43f on 3fd323b9, 2026-11-28; host
  tests and ARM build only, **not HW verified**). Fixes the "Running panel differs from a whole render mid-run" bug
  (ct.t40 / t50 / t60): a whole render took a fresh reading and dimmed the error (the page kept its 2 Hz model in paint
  caches; now held across `invalidate()`), and the grid outline on a finished cell left its green fill (`sync_dots`).
  `exactness_check` covers `ct.t*` (red 3 of 18 before). A rezoom keeps its row diff through needle moves: a fixed PD spec
  point 7985 -> 1443 px of ladder paint, a row 11015 -> 5710 px. Census ct.* -11.6 % px (all scenarios 6.70 M -> 6.48 M).
  Text +360 B, bss +64 B (g_ui). Check on K2: (moot since `k2/pdspec-tool`: the Deep spec stage is gone) a Deep run's spec stage (the framed cell in the Running look); a mid-step
  screenshot shows a judged Δ (a newer reading on a due beat is fine) and the next one no dim Δ; a mid-run rotation;
  heartbeat `stack_free` after the run. Seen on host, unchanged by this branch: a sweep point that moves in the latch's tick
  pairs the new point with the last reading (red Δ for one beat).
- **PD spec engine: no Overvoltage stop on a slow PPS fall; ResultGrid keeps Noted** (`k2/spec-ov-verdict`, 90f60b37 and
  468d21f8 on 56377760, 2026-11-28; host tests and ARM build only, **not HW verified**). (1) A measured PPS move that misses its
  band in the capture window (VBUS falling at 6 V/s, unloaded) re-armed the guard from the new contract (3.3 V) while VBUS was
  near 10.4 V: the guard now keeps the move's old level until Settle sees the new band; a Settle timeout (12 s) with VBUS still
  over the level's guard is the Overvoltage stop. A jump above the old level + 10 % + 1 V still stops within the guard's polls
  (`test_pdspec_engine` slow_pps_fall_keeps_the_old_guard); `test_a_spec_point_is_judged_once_settled` ramps VBUS through the
  whole stage. The runner's own guards (OverCap, CableLimit) are absolute ceilings, no per-step re-arm. (2) `kit::ResultGrid`
  stored each cell's verdict in 3 bits: Noted (8) read back as Pending and a verdict-only change to Noted could paint nothing;
  now base-9 digits in the same 16 bits (`test_kit` all verdict pairs). Check on hardware: a Deep run with no load on a charger whose
  PPS output falls slowly when unloaded passes the PPS series of the spec stage without an Overvoltage stop. Behaviour change: any
  setup level whose VBUS stays over its guard after the 12 s Settle now ends the run on Overvoltage.

- **Running UI port** (`k2/running-ui-port`, a35caba4 + 1e462126 on 469862b5, 2026-11-28; host tests and ARM build only, **not HW verified**).
  What k2/running-ui (f66017b5..0268afeb) had that integ lacked. Home: rows no item or sweep inks stream as one solid fill
  and the slice budget weighs them as fills (census est. ms/frame home.live 3.54 -> 3.16, home90.live 4.82 -> 4.54, px
  unchanged; text +860 B). Running: a test that no toast rides over a handshake window (UFCS included). Already on integ:
  section focus (the cells show the unit only), offer (limit), Err in Hold (Δ), phase, tally, no Cable line, handshake
  in the chip. Dropped: the REG/SLAM/AUTH pill (a pill for a normal state), the Rebal/Cut strip (no box in the ladder;
  Results Notes keeps `rebalanced`), the flight cap and one-row grid tweaks (old layout). Check on K2: Home and a
  landscape Home redraw with no torn or stale rows, a sweep in the hero trend; an FCP / UFCS run shows the chip, no pill.
- **Draw protocol: damage boxes** (`k2/draw-protocol`, 2bbd1d70..59c33604 on 32fbb9d0, 2026-11-27; host tests and ARM build only,
  **not HW verified**). `test_ui_paint_census` + `tools/paint_census.py` attribute panel pixels by page, site and
  cause. Fields, Home qty digits and `kit::Ladder` send only what changed (`glyph_change_box`, Ladder column and rezoom
  diff): -9.5 % px over the scripted runs (Detail -59 %, Running -19..-31 %, Home -16 %), same settled panels.
  Check on hardware: Home, Detail and a Running Deep run show no stale glyph fragments. Next, in order: rail slots, Home
  zoned cells, ListView row diff, charger-test Running fields, coverage-aware erase on page switch, landscape.
  `test_ui_flow_trend` Ramp failure after the merge (k2/trend-fix): a test artefact, it counted the panel mid-slice
  (`painting()` true in base too; W line 44 px base vs 8 px, 96 px in both once settled; all 450 settled frames identical
  across 32fbb9d0 / 3fd323b9). The test now settles before each read.
- **Running view: the ladder layout** (`k2/running-view`, 6dd9cb28 + e7395751, 2026-11-27; host tests and ARM build only, **not HW verified**).
  Lab concept 6b: the run strip, then a volts ladder left (`kit::Ladder`: zoomed scale, pass bracket, target / walk ticks,
  VBUS needle, `kError` when judged out) and the reading right (step chip, phase + limit line, 48 px hero with the mV tail on
  walk / sweep rows, `min ── set ── max` absolute on fixed rows and offsets on PPS / AVS, `Δerr`, the unit's levels as
  cells, a walk as `+0`..`+5`). Replaces the step graph, the full-width unit row, the REG/SWP badge and the limit line
  below the hero (UI_SYSTEM 5.13, "Live run"). The error, the crossed bound and the needle read the value the hero shows
  (a dim `Δ` until the hero's first beat on a new step or level). Text +1892 B, bss -176 B vs 753bbdd8. Open: a sweep's ladder spans the
  whole sweep range (no rescale mid-row), so its ±100 mV bracket is a sliver. Check on K2 in 4 rotations: a Medium run on
  the IQ4 (fixed holds: bracket, tick, needle, bounds, Δ green), a Deep run with PPS / AVS walks (ticks climb, cells
  `+0`..`+5`) and sweeps, a QC3 unit, a source held out of its window (needle, bound and Δ red), a toast ending on
  Running (ladder and column rule intact); digits at most twice a second, `stack_free` in the heartbeat.
  Follow-up (ladder2, 2026-11-27; host tests and ARM build only, **not HW verified**): the scale's ends labelled at the
  axis' top and bottom (a tick label within 12 px of one drops); tick and bracket both 14 px; the PD spec stage shows its
  point like a row (vSrcNew ±5 % bracket, set / bounds / Δ, `Spec n/N` per family, the PDO's limit, the PD cells with the
  point framed; a PPS / AVS point's axis spans its APDO); the identity probe and a spec reset point the vSafe5V baseline
  (never judged); the SVOOC ceiling the VOOC range bracket. Text +648 B, bss +16 B vs bd0d2878. Check on K2: a Deep run
  through the spec stage and the probe, the OnePlus brick with the ceiling stage, end labels in 4 rotations.
  Review (`k2/review-fable`, 5c197204 .. 4f3840aa, 2026-11-27; host tests and ARM build only, **not HW verified**):
  `Ladder::pending` counts a label the budget refused and forgets rows past a box that shrank (a rotation mid-repaint
  deferred on every tick); one `window_of` for the window line, the needle's ink and the ladder; `line_algorithm` for
  a Results range line; the pass-band test at literal edges; the Running docs. Text -112 B, bss 0 vs 0299bed3. Still open:
  a fixed PD spec point repaints the whole ladder; the probe's cells show the last row's cell; a spec point is judged from
  the hero's first beat (a slow 28 -> 5 V fall can flash red); rot1-3 spec / probe renders show other points.
  Follow-up (`k2/spec-probe-fixes`, 98c4b448 + 8651bc47, 2026-11-28; host tests and ARM build only, **not HW verified**): a spec
  level point is judged once settled like a row (`Runner::spec_settled`: contract Ready on its level + VBUS in vSrcNew for 500 ms,
  or the 12 s Requesting timeout; a 20 mV series step keeps it); a spec point with no plan row takes its PDO from the source list
  (limit, one ladder scale per APDO); a frame on a passed cell repaints it (incremental = full repaint); the host harness holds a
  spec point (slow output ramp, late Accept) so fixed points get the row checks, and spec renders show one point per kind in all
  four rotations. Interludes frame no cell on every tick (the framed probe cell did not reproduce on the host: test only). Text
  +184 B, bss 0 vs 3fd323b9. A fixed spec point repainting the whole ladder: fixed in 85bd9936 (`k2/running-exact`, not HW verified). Check on K2: a Deep run through the
  spec stage (no red Δ / bound / needle while a 28 -> 5 V fall settles, green after), a Custom run with PPS off (spec PPS points
  read `NA max`, ladder still), the probe's cells unframed.

- **Running view: the PPS/AVS step walk shows its level** (`k2/running-view`, e55b48a9 + a24c0144, 2026-11-27; host tests and ARM build only,
  **not HW verified**). Superseded on screen by the ladder layout above (graph, `◎`, `tail_fits` gone; `walk_live`, the walk
  decimals and the mV hero tail kept). Phase word `Walk n/5`, `◎` target and `Δ` follow the walk's Request (`Runner::walk_live`, `band_now` at
  the walk level; dim until the walk's base is recorded), the graph zooms to the walk span so each quantum is a ~14-row stair, back to the normal scale on the next row.
  Follow-up (user decisions 2026-11-27): the hero reads to the mV on walk and sweep rows (4 cells at 48 px + the rest in font 24,
  `kit::HeroTail`), the walk hides its pass band (dashed level line, `◎` and `Δ` stay), and the walk's `◎` prints at the step's
  resolution (`◎7.20V`). Open: a 2-digit tail beside `3.25A max` stays plain, beside `140W max` it abuts (question to the user).
  Check on K2: a Deep run's
  PPS and AVS walks (Baseus 140W), the stair climbs, `Walk 1/5`..`5/5`, no full-graph repaint per level.

- **Charger-test Running view: the unit under test only** (`k2/running-view`, 8e85d357 + 0807587f, 2026-11-27; host tests and
  ARM build only, **not HW verified**). Superseded by the ladder layout above (unit row, REG/SWP badge, step graph gone). Run strip (done/total, pass/fail/skip, clock, progress rule), the unit row (stage name
  for handshakes, spec, ceiling, probe), the VBUS hero with REG/SWP and the announced limit, and a step graph (trace, pass band,
  `◎target±window`, `Δerr`, Hold tick, `Retry N`). No grid follow, no PLUS/MINUS scroll, no toasts. Text +1156 B, bss +264 B.
  Validate on K2 in 4 rotations: a Medium run on the IQ4 (fixed holds: band, Δ green, tick at Hold), a Deep run with PPS and
  AVS sweeps (band climbs, trace follows), a legacy unit's handshake (stage cell), the spec stage, a charger without a rating
  (limit left blank, k2/tidy-140); digits change at most twice a second, no flicker in the graph, `stack_free` in the heartbeat.
- **START after a finished run: the run's leftover 5 V contract no longer refuses the Ra** (`k2/start-ra`, 2026-11-27; host tests and ARM build only, **not verified on hardware**)
  - Cause: `release_run()` drops the run's Rd, but the driver keeps the unheld Ready contract for `pd::kSinkIdleLingerMs` (30 s). `ra_set(true)` counted it as a foreign contract (`emkra::check`: contract, no own hold), so a spoof START inside those 30 s read "Ra refused: contract live"; after 30 s the contract is gone and START works. Device and remote START share `confirmed_start()` and fail alike in the host tests; why the remote START passed on the bench is not proven (most likely it came after the linger). k2/running-view does not touch this path.
  - Fix: the charger test marks its run's end (`fusb302::run_left_mark`, cleared by the next run's Rd, a user Request or a detach); `pd::run_left_hold` joins the Ra's own holds, like a re-read's leftover. Other tools' ends (PD Stress, PD Spec, twin) set no mark.
  - HW to check: a spoof run to Done, then within 30 s Review OK OK: Waiting then Running with `[EMKRA] on`; START after 30 s still works; `pd attach` + `pd release` after a run, then START: still refused.
- **Results PD line drill-in** (`k2/pd-line-drill`, `b9a820da`, `1295db5b`, `1823a313`, 2026-11-27; host tests and ARM build only, **not verified on hardware**): OK on a line of the Results PD block lists the steps behind that line's chips (a PPS / AVS line its APDO with the sweep, a fixed line exactly its levels). The PD steps no chip shows (skipped EPR levels, not-offered placeholders) sit on the `Skipped` row, which opens its own steps with their reasons. Footers count the line on Results and Steps and name its kind (`PD:`, `PPS:`, `AVS:`, `EPR AVS:`). Range footer decided 2026-11-28 (`k2/results-sweep`, `cce6182c`, host tests and ARM build only, **not verified on hardware**): reach then counts (`PPS: 3.3-11V, 6/6 pass`), the reach wins when both do not fit. The Results grid lists Xiaomi once (no `OEM Xiaomi` row beside the chain row). Done 2026-11-28 (`k2/results-sweep`, `0b969204`, `a8e0d4f9`, `9c92dee5`, host tests and ARM build only, **not verified on hardware**): the never-offered EPR / EPR AVS placeholders sit on a dim `No offer` row (footer `Not offered by charger`, cells None, Steps/Detail `NOT OFFERED`), no longer `Skipped`; a step's Detail reason never cuts (short reason words, font 12 fallback at x76, `test_ui_no_truncation` walks every reason). The Results header's skip count (and Running's) leaves the not-offered steps out (`k2/results-sweep`, host-tested only). 2026-12-05 (`k2/qa-fixes-1205`, 1d61270c, host-tested only, **not HW verified**): a Light run's listing is no skip either, and `charger_summary.py` and the web tally count the same steps (QA saw header `1S` beside summary `2 skip`). HW to check: a run on an SPR-only charger, Results `nS` equals `k2_remote ct` `n skip`. Running (`cfa06891`, `f5f2111b`, not HW verified): a PPS / AVS sweep and the spec points zoom the ladder on the set point; the phase line reads `Sweep n%`. HW to check (2026-11-28): sweep zoom + `Sweep n%`, spec-point zoom, `No offer` on an SPR charger, range footer counts, a long Detail reason in font 12. HW to check: Results -> OK on `PPS 3.3-21V`, an AVS line, the fixed line and `Skipped`, the Steps lists and footers, Detail and BACK; a Xiaomi charger shows one Xiaomi row.
- **Results: per-row Steps** (`k2/steps-per-row`, `f01dc1c0`, 2026-11-30; host tests and ARM build only, **not verified on hardware**): OK on any Results row lists only that row's steps, with its grid line on top. `QC2` no longer lists the whole QC/UFCS family (QC2B, QC3, QC3B, QC3+, UFCS each open their own); every legacy unit, `Xiaomi` and the VOOC level rows likewise (`VOOC` its lead unit, `SVOOC` the SVOOC and SVOOC65 units). Cause: `ChargerTestSession::picked()` returned the row only for the PD and Xiaomi families. Saved cards (Tools > Charger results) have no Steps page (OK = value toast); their stored steps follow the same `row_has` (host-tested). HW to check: a full run, Results -> OK on QC2, QC2B, QC3, UFCS, FCP, VOOC, SVOOC, a PPS line: each Steps list holds only that row, BACK lands on the same row. **HW verified 2026-11-30** (1.3.0-706-57e8f6d1, Baseus 140W, medium run 40P 0F 13S): OK on each of PD (fixed + EPR), PPS 5-11V, PPS 5-21V, AVS 15-28V, Xiaomi, UFCS, QC2, QC2B, QC3, QC3B, QC3+, Skipped (VOOC/VIVO) and No offer lists only that row's steps under its grid line; BACK lands on the same row; PSP low 6264 B (runs/steps-per-row-hw).
- **Results: fact rows list their protocol's steps** (`k2/fact-rows`, 2026-11-30; **verified on hardware** 2026-11-30, 1.3.0-718-a4be4a42, OnePlus 120W: top port C-to-C `OPPO SVID 0x22D9` lists the PD and PPS steps only; USB-A to C `OPPO no auth` and `SV cap <=11.0V 10.9A 120W` (two lines) list VOOC 5V, SVOOC 5V and SVOOC65 5V only, each under the fact's lines; BACK lands on the row; PSP low 6264 B): OK on a note row lists only the steps of its protocol, not every step. `SV cap` and the `OPPO` cable word: the VOOC family; `SCP cap`: SCP; `SOURCE rebalanced`, the QC label, `OEM <vendor>`, `OPPO SVID 0x22D9`, `Mi Turbo` (the auth is PD; the row shows only on a run without the Xiaomi unit): every PD step. A protocol with no steps opens an empty Steps page, its strip blank but Back. Done 2026-11-30 (`e8df9f1f`, `0f30f17f`, `46604887`, host tests and ARM build only, **not verified on hardware**): every fact row fits two grid lines (K2 words short: `SV cap <=11.0V 10.9A 120W`, `OPPO SVID 0x22D9`, the QC label with its values alone; the stop time, abort cause, "claimed", "discovery only", "via PPS" / "Qualcomm VID" stay on the web) and heads its Steps page with its grid lines (a second line has no label). Gap: a Medium run's card carries no SVOOC ceiling, so its stop time reaches the web only through the dashboard's live readout. HW to check: a run with VOOC units (OPPO / SV cap rows) and a vendor VID (OEM row): OK on each lists only its protocol under the fact's lines, BACK lands on the same row; a Deep VOOC run's `SV cap` reads two lines.
- **Results: QC words and SV cap abort cause** (`k2/fact-words`, 2026-11-30, host tests and ARM build only, **not verified on hardware**): the QC label row keeps "via PPS" / "via PD" / "Qualcomm VID, PPS" for every kind whose worst case fits two grid lines (QC4+, QC5, Samsung SFC 2.0/3.0); Moto TurboPower keeps its values alone (`report_card::qc_row_words`, per kind). An aborted `SV cap` row shows the cause instead of the watts (`<=12.0V 10.9A edge storm`); no cause recorded keeps `... 131W aborted`, no accepted ask `<=8.0V none aborted`. HW to check: a QC4+/QC5 or Samsung PPS charger's Results row reads its words in two lines; an aborted Deep SVOOC run (e.g. a sink on the other port) reads the cause.
- **SysTick stamp race fix, gate-derived IRQ tiers, fault-on-nested MSP accounting** (`k2/irqfix`, 2026-11-27; host tests only, **not HW verified**)
  - **SysTick in tier 0 (`beff440e`)**: an `EXTI15_10` INT_N `systick::micros()` stamp that preempted SysTick between entry and `g_millis++` read 1 ms behind (pdtrace RX stamps). SysTick now shares prio 0 with the protocol IRQs; `sample()`/`micros()` unchanged (byte-identical); SysTick blocks tier 0 for ~50 cycles. Nested ISR stack 824 -> 692 B.
  - **Gate derives tiers (`94dda604`)**: `tools/stack_depth.py` `irq_tiers` reads the priority writes (IRQn enum + vector table); the stack step fails on an unmappable priority write, an untiered vectored handler, a tiered handler missing from the call graph, or a time-base reader that can preempt SysTick.
  - **Fault on nested ISRs (`7adc8778`)**: MSP needs nested ISRs + fault frame + `[FAULT]` path (692 + 104 + 804 + 64 B); `_msp_size` 1344 -> 1664 B, PSP 12096 -> 11776 B (3912 B free after the worst path).
  - **On the K2 (2026-11-27, 1.3.0-250 with the hotfill merge, Baseus 140W, no load)**: full default charger test 40 pass / 0 fail / 17 skip, no reboot (PD, EPR 28V, PPS, AVS 15-28V, UFCS, QC2/QC3); `msp_size` 1664, `msp_low` 1508 B free, `psp_low` 7848 B free. Still to check: D+/D- sniff, SVOOC trigger.
  - HW to check: `k2_remote.py memory` `msp_size=1664`, `msp_low`/`psp_low` sane after a PD + USB session; PD trace RX stamps never step back ~1000 us against neighbouring entries.
- **Flash tools follow the 0x080CB000 map; native pages restorable** (`k2/flashtools`, 2026-11-27; host tests and ARM build only, **not verified on hardware**):
  - **Web flasher (`3ff6ec59`)**: `k2boot.js` FS_START 0x080BF000 -> 0x080CB000 (the recovery container was cut 48 KB short); `test_k2boot.mjs` cross-checks it against `link.ld`, `flash.hpp` kFsBase and `k2_flasher.py`.
  - **Native restore (`366a8426`)**: `k2_flasher.py flash ORIGINAL.k2 --restore-native <backup>` and `restore-native <backup>` (original firmware installed, K2 in DFU) write 0x080E0000..0x08100000 back through the bootloader, per 2 KB sector where it differs, read back per sector, reported by page. Refuses a backup whose `flash.bin` holds our volume superblock (checked on runs/: 2026-11-09 backups accepted, 2026-11-27 ones refused), a SHA mismatch, `native_nvram.bin` alone (`--any-backup`), our firmware installed or being flashed; a refused sector stops the flash. A partial backup now stops a flash of this firmware. Dropped `--restore`, the carry stubs and `k2_remote fs restore`.
  - **Cleanups (`61b26403`, `f7be5104`, `cc6b2449`)**: Store op 4 reclaim retired (BadArg, id reserved; `k2_remote fs reclaim` gone); `fs::Rings` keeps On 0 / Off 3; flash.hpp self-include and usbcfg `import_legacy` stub removed; dead `host-build/lfs_dump` target removed.
  - **Docs (`47ae1fe7`)**: README "Going back to the original firmware", USER_GUIDE, HANDOFF, ARCHITECTURE and header comments now say the volume covers the native pages.
  - **Verified on the K2 (2026-11-27)**: factory-wipe (105 sectors) then `flash K2_RECOVERY_5.8.k2 --restore-native runs/k2-backup-20261109T094922Z`: "1 sectors restored, 63 already right, 0 refused" (0x080E3800 library written and read back), stock 5.8 booted; back via MINUS replug (auto-DFU cannot leave stock). Needs a trimmed original image: the padded 2026-11-05 recovery file (914,752 B) is refused as reaching 0x080E0000.
  - **Check on hardware** (done, above): whether the bootloader erases and writes above 0x080E0000 (only reads are proven). With the original firmware's `.k2` and the pre-layout backup: `k2_remote.py factory-wipe --confirm`, then `k2_flasher.py flash ORIGINAL.k2 --restore-native runs/k2-backup-20261109T094922Z` (against the 2026-11-27 10:35 backup state: 25 sectors differ, 0x080E3800 library included, the kept page 0x080FF800 does not; expect "25 sectors restored", or the per-page list with "refused"); then the original firmware boots with its e-marker library. If refused: the fallback is a factory-wipe-style op in our app (the flash guard already covers 0x080CB000..0x080FF800): unmount, program the native sectors from host data, enter DFU without booting again.
- **Zero-wait window fill** (`k2/hotfill` `6bc7647d` / `4590a9f5`, 2026-11-27; host/build only, not HW-verified): `tools/hotfill.py` ranks the cold functions the hot block calls into `build/hotfill.ld` (lambdas of hot functions and cold code the interrupt handlers reach first; then by call distance: poll/tick/service/on_message entry points, callees of `K2_HOT`-marked functions, callers one step closer, size class); `link.ld` places them right after `__hot_end` (`__hot_fill_start..__hot_fill_end`), and what does not fit runs on past `0x08040000` with no error. The Makefile links again only when the list changes (clean tree: two LTO links); clean and incremental builds give a byte-identical `.bin`. Default build: hot block `219,616 B` unchanged; the `25,068 B` after it held `7,176 B` of ranked callees by link order, now `25,068 B` (window `100 %` hot or ranked; `vooc::Decoder`, `Reread`/`Identify::on_message`, `session::poll` stay in); `58,284 B` of the list lands past the window; `.text` `+88 B` at a clean `HEAD` (alignment padding), `.bss` `+0`; no object moved to speed flags. `K2_SELFTEST=1`: fill `7,192 B`, every selftest `touch` target below the window except the `ws_slow` canary. Gate step "hot" prints the fill as info only. `K2_HOT_BLOCK=0` builds have no fill; `CLANG=1` gets an empty fill (lld `INCLUDE` untested). Open: `make perf-check` (`K2_SELFTEST=1`) on a K2; the rank is a static call-graph heuristic (no profile).

- **Twin UI flicker fix, unproved compat icons, `packstore` twin migration, Saved Reports header fix & `K2_NET` gate removal** (`k2/twin-packstore-fix`, 2026-11-27; **inline HW verified** on `1.3.0-227-638ebde7`, `Icon::Bolt` compat icon colors host-tested only until charger-only attach):
  - **Twin UI flicker fix & compat icons (`k2/twin-flicker` `78c8c8ca`)**: Fixed Twin UI flicker and added green/amber/red `Icon::Bolt` unproved compat icons (`include/k2/ui/ui_twin.hpp`, `src/ui/ui_twin.cpp`, `tests/test_ui_twin.cpp`).
  - **`packstore` audit & `twin::Library` migration (`k2/packstore-twins` `a56c0587`)**: Audited `packstore` and migrated `twin::Library` onto `packstore` (`/twin/NN.pk`; `include/k2/twin/library.hpp`, `include/k2/core/fs_maint.hpp`, `src/drivers/fs_flash.cpp`, `tests/test_packstore.cpp`, `tests/test_twin_lib.cpp`, `tests/test_volume_budget.cpp`, `tools/logdb.json`).
  - **Saved Reports header fix & `K2_NET=1` gate removal (`k2/twin-packstore-fix`)**: Removed leaking `CompactKind::Header` separator rows (`USB PD` empty / `Xiaomi` duplicated) from Saved Reports (`src/ui/ui_cards.cpp` `oem.headers = false`); disabled `K2_NET=1` in `make hard-gate` (`tools/gate.py` — pre-existing `71,404 B` FLASH overflow vs 798 KB shipping partition).
  - **Hardware verification (2026-11-27, `1.3.0-227-638ebde7`, `HW Q6.03`, inline live load `19.7–20.0 V`, `0.6–2.4 A`)**: Pre-flash backup `runs/k2-backup-20261127T031648Z`; LittleFS `11/89` blocks (`22.0 KB`), both saved twins (`GOOGLE 33W` `18D1:4EE1` 63 B, `LENOVO 65W` `17EF:A5B2` 71 B) migrated cleanly into packstore format 4; Twin List / Detail / Details screenshots (`runs/hw-verify-twin/`) showed zero body or footer flicker; `>700 s` uptime, `0` crashes/faults, stack low free `8,960 / 12,096 B`, IRQ stack low free `1,112 / 1,344 B`, static RAM `82.7 / 96.0 KB`, flash free `55.2 KB`, slowest save `8 ms`. Note: `Icon::Bolt` green/amber/red states are host-verified (`test_ui_twin` 366/366) and not yet visually observed on a charger-only connection (`e.have == false` on inline live load).

- **Architecture cleanup: 798 KB app flash, unified LittleFS, 3-tier IRQs, hot-block expansion, LCD/UI RAM-for-perf** (`k2/arch-cleanup`, 2026-11-27; **inline HW verified** on `1.3.0-222-15e0ea75`, active non-inline charger-test PD/QC/UFCS/SCP sweeps still pending):
  - **Lightweight `gate` + `hard-gate` split (`7a2b0a04`)**: `make gate` runs the core 10-step verification loop; `make hard-gate` runs `K2_NET=1`/`K2_SPECROWS=1` builds and `test-specrows`; dropped obsolete `check_64bit` (covered by `check_map`).
  - **798 KB app flash & unified 89-block LittleFS (`c1b80557`)**: Expanded app ceiling in `link.ld` to `0x080CB000` (798 KB); unified LittleFS to 89 blocks (`0x080CB000..0x080F7800`) + 32 KB debug ring (`0x080F7800..0x080FF800`), keeping the top page (`0x080FF800..0x08100000`); removed legacy flash migration/growth/proof-scanning (`legacy_proof`, `legacy_wipe`, `fs_grow`, `report_card_move`, `fs_carry`, `lfs_dump`).
  - **3-tier NVIC IRQ priorities & nested MSP accounting (`1dc02e7d` / `b0f1a913`)**: Enabled `PRIGROUP=0` in `include/at32f403a_407.h` and `src/core/main.cpp` (Tier 0 prio 0: `EXTI15_10`/`TMR7_GLOBAL`/`EXTI2`/`EXTI9_5`; Tier 1 prio 4: `USB_HP_CAN1_TX`/`USB_LP_CAN1_RX0`/`USBWakeUp`; Tier 2 prio 8: `SysTick`); updated `tools/stack_depth.py`, `tools/gate.py`, and `tests/test_gate.py` for nested MSP depth accounting (`824 B` nested ISR sum + `64 B` margin <= `1344 B` `_msp_size`).
  - **RAM-for-perf LCD/UI batching (`674e2bc3` / `5214fcea`)**: Expanded `lcd.cpp` DMA ping-pong buffers (`256` -> `512` px) with consecutive `stream_pixels` batching; added `render_rows_fast()` in `text.cpp` and a 4-entry RGB565 blend LUT cache in `gfx.cpp` (`+2,144 B` `.bss`).
  - **Zero-wait hot-block expansion & refocused `K2_SELFTEST` (`fd9ae9f5` / `268bc41c`)**: Pruned dead lambdas in `link.ld`, promoted PD/FUSB302/fast-charge/ADC/power hot paths below `0x08040000`, and added deterministic DWT-cycle + `zw=1` selftests (`fc_classify`, `ufcs_codec`, `fc_proto`) in `src/core/math_selftest.cpp`.
  - **Hardware verification (`runs/hw-arch-cleanup/report.md`, 2026-11-27, K2 `HW Q6.03` inline with laptop + 65 W charger, `VBUS 20.04 V`)**:
    - `K2_SELFTEST=1` (`779,764 B`): `selftest` x3 passed **27/27** (`zw=1` on all hot checks; `fc_classify` `54,534`, `ufcs_codec` `8,903`, `fc_proto` `1,992`; `text_aa` `693,885` [-18.1%], `text_big` `626,686` [-22.2%]); `fs check` `2/89` blocks ok (`rings="on"`); `psp_low=8960/12096`, `msp_low=1112/1344`; `debug lcd` `dma=ok transfers=2278 stalls=0`; 4 screenshots (`home`, `detail`, `connection`, `tools`) clean; 0 `[FAULT]`.
    - Shipping `K2_SELFTEST=0` (`759,256 B`, `57,896 B` free to `0x080CB000`): `fs check` `2/89` blocks persisted across reboot (`rings="on"`); `psp_low=8960/12096`, `msp_low=1188/1344`; `dma=ok transfers=1916 stalls=0`; 0 `[FAULT]`.
    - Remaining on hardware: non-inline active PD/QC/UFCS/SCP charger-test sweeps under nested IRQs.
- **PD 3.2, VID:PID fallback, and QC / legacy fast-charge fixes** (`k2/pd-audit-card-steps`, 2026-11-26; host tests and ARM build only, NOT verified on hardware):
  - **PD core & limiter (`k2/fix-pd-core` `67bf132f`)**: `Sink::release()` defers/cancels during `EprEntering`/`EprWaitCaps`; `EPR_Mode(Exit)` GoodCRC clears `st_.epr_mode` + Hard Reset on TX failure; `update_rev()` uses `spec_rev >= 2 ? 2 : 1`; `pd_limiter::request_complies()` checks AVS `r.mv < fp.min_mv`; `decode_rdo()` decodes `PdoType::Battery` 250 mW `op_mw`/`max_mw` fields.
  - **Legacy & QC (`k2/fix-legacy-qc` `b2369316`)**: A-to-C BC1.2 DCP unblocked (`dcp_check_allowed` + `band_5v` `p.quiet` exemption); `UsbData` 700..1000 mV scoped to `band_5v()`; `qc3_poll()` step-learning gated on `n >= min_learn && qc3_settle_.stable()`; `Engine::validate()` QC3+ 20 V Class B cap; `Unit::Ufcs` moved before `Qc2/Qc3/Qc3Plus` in `kDefaultUnits`.
  - **VID:PID UI & remote (`k2/fix-vid-ui` `caf6de32`)**: `pd::real_vid()` + `pd::resolve_vid_pid()` (`vdm.identity` -> `ext.mfr` -> `ext.caps_ext`); `source_rows()` / `details_rows()` / `Remote::identity()` / `capture_identity()` fallback + `VID:PID` alongside `mfr.name`.
- **Cards screenshot speed** (k2/cards-shot, 2026-11-26; host tests and ARM build only). The Charger results list caches what its visible rows draw (by card number, dropped on a store write); the open card reads only when the selection moves and a refused read keeps the last card. Cards leaves `capture_needs_scratch()`: 40 six-row strips instead of 240 one-row strips, 0 card reads per capture (was 2424 list / 303 card on the host). Text +276 B, bss +96 B (page arena). Validate: `time k2_remote screenshot` on the Charger results list with 27 cards < 1 s and on an open card; the images match the panel.
- **No marker gap** (k2/no-marker-gap, 2026-11-26; host tests and ARM build only). A RowList with no marker on any row starts text and note at x8 (note box 194 px); a list with any marker keeps x28 for every row (`kit::text_x`). E-marker delete confirm follows. 63 of 704 renders change. Text +148 B, bss 0. Validate in 4 rotations: Settings, Tools, Battery, K2, Twin detail/Details, USB link, Ra guard refuse (text at x8); Charger test picks, Spoof (still x28); scroll a list while a row flips marker.
- **Twin polish** (k2/twin-polish, 2026-11-26; host tests and ARM build only). (1) How a twin was learned is stored by the learner (record version 4, pd_rev byte bits 5:4): `device alone` / `inline sniff` / `inline asked`; older records read dim `not recorded`; `twin show` reads the stored value. (2) Twin detail with no charger: dim `gets none`, contract `no charger`, facts `none`, never `--`. (3) Details page: sink PDOs as the charger-results ResultGrid (neutral Noted cells), then the rows. Validate: re-learn twin 1 by sniff inline -> Details and `twin show` say `inline sniff`; VBUS 0 -> detail shows no `--`; Details grid + scroll in 4 rotations.

- **Card identity probe + cards set-id** (k2/card-vid, 2026-11-26; host tests and ARM build only). Validate: a PD charger
  run logs `[PROBE] done ok=<nonzero>` then `[PROBE] card id vid=<nonzero>`, the new card exports a vid; `k2_remote cards
  set-id <no> --vid .. --pid ..` fills a vid=0 card (auto name appears), refuses a card that has one and during a run.
- **Charger results card in the Results grid** (k2/cards-grid e6e81b60, 2026-11-26; host tests and ARM build only). The open card shows its results as the charger test's ResultGrid (UI_SYSTEM 5.10 "Report card"): PD (SPR top passed, first failed target, EPR levels; a skipped level struck), each range with its current bracket and `caps`/`at` cell, each legacy protocol (`no reply` grey), then Notes (Handover, QC, OPPO/SCP, Xiaomi). PLUS/MINUS move the unit focus and scroll, OK opens the unit's sheet. The card stores no per-level ladder or per-level current, so those are not drawn. Validate in 4 rotations: a card with PD, PPS, QC and a failed level; scroll to Notes and open it; Back/Del and Long OK share still work.
- **Twin Details page + device-source state** (k2/twin-details, 2026-11-26; host tests and ARM build only). Detail gains a `Details` row (read-only page: name, how learned, PD rev, VID:PID + vendor, every sink PDO, the Request, SVIDs/modes; UI_SYSTEM 9.10). Device column shows a variable/battery PDO; limit text clears the hairline; USB hidden on screen (shell keeps it). A dual-role phone alone powering the K2 (DRP + USB comms, not inline): no prediction (list, detail, shell `twin predict`), dim `none` / `no charger`, and Learn starts Identify. Validate: Pixel alone sourcing 5V 0.9A -> Learn reads it, detail shows the no-charger state; a charger still predicts; Details scrolls in 4 rotations.
- **Storage layout 750 KB app + packed stores, twin on** (k2/storage2, 2026-11-26; upgrade, cards, cables, fs check verified, see Verified; the rest below not yet on the K2). App region 750 KB (fs base 0x080BF000, 66 blocks, grown 105 + 16-sector debug ring), `K2_TWIN=1` default (6fdd52b3, 40bd5864); transition captures in the debug ring (bdb21ce1); battery progress in `/bt/live.rec` (45deec47); journal floor + "Storage full" for twins and battery runs (758104d8); slowest save in `memory` (f346a2ee); `fs check` / `fs scrub` (d62dc1bd); card save retried while scratch is held (a0f06634). The base move formats a unit of the old layout (since c1b80557 the 0x080CB000 layout wipes as well; the k2/carry `--restore` path, `fs restore`, the card move and `fs reclaim` are removed, k2/flashtools). Validate: `memory` shows card/BB storage on; a charger test with a failed row shows its capture; `fs check`, `fs scrub`; a battery run cut mid-phase resumes from `live.rec`. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: `memory` shows `card/BB storage: on` (`stack_low 6888 B`, `irq_stack_low 1432 B`, `slowest save 25 ms`); `fs check` `ok, 26 of 89 blocks used` (`cards 48 in 13 files, 13 blocks`). `fs scrub`, failed-step capture, and `live.rec` resume not tested.
- **Packed card store + one debug ring** (k2/packstore, 2026-11-26; host tests and ARM build only). Report cards live in packed one-block files under /rc (merged when the link is quiet; a run's card goes to /rc.run first); the 22-sector card ring is moved into /rc at boot, then erased, and the volume grows 111 -> 129 blocks; one 16-sector debug ring (BB, kind 'B') at 0x080F7800. The rest landed in k2/storage2 (entry above), on 105 blocks. Validate: boot a K2 with cards on the old ring, `cards list` unchanged, `fs` shows 129 blocks, BB captures survive, power-cut during the first boot resumes.
- **UI audit fixes + DECISIONS** (k2/uikit, 2026-11-26; host tests and ARM build only). Link slices paint through kit::paint_identity; truncation note in StrBuf (Home no-meter text, op_/chip buffers grown); unit spaces, plain C, volts-first E-MARKER; one name each (Charger results, PD Stress, Twins); Home attention = 5x5 running dot; Link normal states dim text (Ident::Plain); notes in sentence case; navy rail title cell with kFocus border; dim tails, On/Off toggles; K2 header = identity block (list y64); no idle flow dash; dim words for empty fields (Home boxes, Detail, Lines, Loop probe, Ripple, twin USB; Detail CC/D+/D-, Numbers rail R and twin gets/fixed still show `--`). Text -1076 B, bss 0. Validate on K2 in 4 rotations: Link overview, Home idle / no meter / live with a box attention dot, Settings (K2 header, On/Off), rail title cell on every page, Detail and Lines with nothing plugged in.

- **Link > Sink "Save as twin"** (k2/twinsave, 2026-11-26; K2_TWIN only, host-tested only). Sink Actions row after `Ask device`: saves the device record the K2 holds (current Identify > this attach's interrogation > sniffed identity + Sink_Capabilities + contract) at once; with none, inline, OK arms (`Resets the link. Confirm`), OK again runs the inline interrogation and saves its answers. Toasts: UI_SYSTEM 9 learn copy. Remote: `k2_remote action twin-save [--confirm]` (ACTION id 7). Validate inline (charger -> K2 -> laptop): Ask device then Save as twin (no reset, `Twin learned`); fresh attach, Save as twin twice (reset, `Twin learned`/`Twin updated`); Back during the run (`Stopped. Link reset`, nothing saved); `twin list` shows the device. **HW 2026-12-02 (`1.3.0-776-df715df6`)**: inline `action twin-save` refused with `NEED_CONFIRM` (`needs --confirm`); `action twin-save --confirm` + `CMD.TWIN [11, 0]` completed in `5068 ms` (`phase: done`, `match: same contract`, `learn: ok`, saved Twin 4 `learned: inline asked` from sniffed 9V 3A request, `stack_low 6568 B`); UI confirm/re-save toast, Back abort, and `Ask device` -> `Save as twin` (no reset) still unchecked.
- **Tools menu updates, PD Limit 4-step wizard & Black Box reader compaction** (k2/pd-limit-wizard, 2026-11-25; host tests and ARM build only, not verified on hardware). Tools menu: renamed `Request voltage` -> `PD Request`, `Cable R` -> `Resistance`, `Spoof cable` -> `Spoof`, `Report cards` -> `Charger results`, and moved `PD Limit` right after `PD Request` (row 1). Reworked `PD Limit` into a 4-step Charger-Test-style wizard with OppRail step dots: (1) Protocols (`Fixed`, `PPS`, `SPR AVS`, `Review & Apply`[, `Reset link`]), (2) Neighbor-tape Voltage stepper (Fixed snaps to charger PDOs with kept-PDO chips; PPS in 0.5 V steps; SPR AVS `Off`/`15V`/`Max`), (3) Neighbor-tape Amperage stepper (0.25 A steps + live wattage ceiling), (4) Review & Apply/Off/Reset with KV summary and live forged offer preview. Compacted `BlackBoxPage` reader (reclaimed 22 px top gap, slimmed VBUS strip to 22 px, adapted list rows & strip width to `c.w`/`c.h` for 240x240 portrait & landscape) while keeping per-charger grouping with dividers and chevrons. Text 708,384 B (`app_end_exclusive` `0x080B11E8`), bss 103,184 B. Validate on K2 in all 4 rotations: Tools order & labels, PD Limit Fixed PDO chips / PPS 0.5 V / AVS / Review & Apply (live inline confirm + Off), Black Box grouped list + reader rows in portrait & landscape.
- **Shell compaction** (k2/shell-compact, 2026-11-25; host-tested only). Packed lab table, one packed-text writer, self-naming lab lines, constexpr option rules: text 705044 -> 704460 B (-584), no output change. Validate: `help`, `state`, `vbus`, `lcd show`, `accp ping` refusal text unchanged.
- **Node web tests on by default** (k2/webtests, 2026-11-25; 39c44a00, 5524e2e4). The 14 node suites in `make test` now follow `K2_WEBUSB` (default 1) instead of `K2_WEB`; 7 stale tests resynced (K2_P literals, 7 ring pages, Terminal tab) and the web Spec-section short labels now match `spec_text.hpp`. Validate: Charger test grid labels on the dashboard. **Superseded (k2/webtests2, 2026-11-26; 6a2cefa2 + the K2_WEB removal):** every web page test (node, the Python JS checks, the JS id table) runs unconditionally, not tied to `K2_WEBUSB`; `K2_WEB` is deleted: the net host tests always run, the gate's net / specrows firmware variants follow `K2_NET=1` / `K2_SPECROWS=1`.
- **Shell drops terminal key sequences** (k2/sharrows, 2026-11-25; host tests only). Arrow keys, Delete and F-keys (CSI `ESC [ ... final`, SS3 `ESC O x`, `ESC x`) are discarded whole instead of leaving `[A` in the line; Enter mid-sequence still runs the line (f023c75b). Lab unknown verb now reads "see help". Text +64 B. Validate: in a serial terminal type `sta`, Left, Up, `te`, Enter -&gt; state runs; Up then Enter -&gt; empty line, no "unknown command".
- **k2sh host terminal and shell escape fix** (k2/k2sh, 2026-11-25; host tests only). `tools/k2sh.py`: one REPL over every k2_remote subcommand (in-process, lock per command, readline history/completion, help, :json, watch, -c) plus `!`/`sh` passthrough to the CDC shell with msg# decode. Firmware: `shell::feed` drops ESC sequences whole, so an arrow key no longer leaves `[A` in the line (text +60 B). Validate: picocom on ttyACM, type `st`, Left/Up, `ate`, Enter: runs `state`; k2sh `state`, `watch -n 1 state`, `!diag` while another tool runs between commands; replug mid-session, next command works.
- **Web dashboard Terminal page** (k2/webterm, 2026-11-25; Node and headless-Chrome tests only, fake K2). New `#term` tab in `tools/web/k2.html`: a command line over the existing K2Remote (k2_remote.py names: state, pdos, emarker, identity, memory, press, page, stop, action, ...), help, Tab completion, history in localStorage, watch, Ctrl-C/Ctrl-L, Stop and key buttons for phones. Logic in `tools/web/k2term.js`, embedded by `make web-sync`. Validate on a K2 over WebHID and WebUSB on desktop and Android Chrome. The device CDC shell arrow-key garbage (ESC sequences in `feed()`) is not fixed here.
- **Link overview slices: facts only** (k2/slice-facts, 2026-11-25; host tests and renders only: runs/slicefacts/png_before, png_after, sheet_*.png). A slice's small lines show only facts the head and chips lack: action hints go (Open to..., Use either port, Identify or interrogate, Reset & re-read..., Try with charger attached, Flip one of the two cables) and so do restatements (Plain cable/No e-marker chip beside PLAIN, No device on far port under None, K2 draws power itself beside K2 SELF, No PD offers beside NO PD, EPR beside PD3.1, Ready beside OK). A slice with nothing new shows its head alone at the same height; a lone second line moves up (aac7fbff, 8d71ad4a). Text -440 B. Validate: Link with nothing attached reads CHARGER No charger / CABLE Not read VCONN OK, No VBUS / SINK None; a chipless cable alone reads 60W PLAIN, 20V 3A; a charger + read cable + phone keep their offers, VID/speed and request lines; four rotations, no cut text.
- **Bare-cable unplug check on the Link pages** (k2/cable-presence, 2026-11-25; host tests only). With a bare cable read shown live on the Link overview (ring view included) or the Cable place, screen on, VBUS dark, link detached, nothing inline, no charger/sink/hold of ours on the port and no port owner (Ui::auto_read_block, scan, listen, survey), the pull-down probe runs every 3 s (`fusb302::presence_probe`, quiet, leaves `pull_down()`); two "none" in a row = LAST (`[CABLE] presence: cable gone`). Orientation A reads idle CC2 only, no pulse (7413ff50). No pulse at the Dim low clock (af14c45f), so a dimmed K2 sees only an A-orientation unplug. Each pulse blocks the loop ~360 ms. Text +620 B, bss +16 B. Validate: bare cable, B orientation, read, stay on Link: unplug -> LAST within ~6 s; A orientation: same with no VCONN pulse; dimmed: no pulse; 20+ pulses with the cable in: wait/cross verdict and Charger slice unchanged; a dark phone on the far end: no pulses; PLUS held during a pulse.

- **E-marker scan re-asks the first variant after a fallback answer** (k2/emk-svdm2-retry, 2026-11-25; host tests only). A flaky 240 W USB4 cable missed PD3/SVDM 2.0 once, answered PD2/SVDM 1.0 and read as 5A 20V Gen2 (1.2.0-444). When a fallback row answers and row 0 got no GoodCRC on that orientation, the scan re-asks row 0 up to 2x with fresh MessageIDs and keeps its answer (log "first variant answered on re-ask"); the learn identity walk does the same (7e5d7ca7). Text +432 B. Validate: scan that cable repeatedly; it shows 5A 50V EPR USB4 80G (a miss of all three re-asks still downgrades); a Baseus 100 W C-to-C still reads (two extra windows, ~160 ms).

- **Cable slice LAST on every past read** (k2/cable-last, 2026-11-25; host tests only). The Cable slice gets LAST (and the Cable place head dims) after any detach, VBUS-only included, after the inline sink it was read with leaves, and after a re-read that heard nothing (failed VCONN scan, sniff listen window over); a fresh read clears it. Only a CC detach drops the held cable at the next attach (bd2924a4); an Ra-mode VCONN refusal is no read (63005f8d). Text +168 B, bss +8 B. Validate: unplug the charger with the cable read: Charger and Cable both LAST; replug: the cable stays LAST until the charger's SOP' read; a bare non-answering cable after a good read: Read again, the read stays, LAST.
- **Cable place grey with LAST after a failed re-read** (k2/cable-place-last, 2026-11-25; host tests only). While the read is LAST the Cable place head shows one LAST pill instead of the W/EPR/speed chips and every row paints grey (no kAmp/kVolt/kOk), full-read rows included; a good read brings colours and chips back (5c48367e). Text +128 B, bss 0. Validate: a bare cable read, then Read again with it unplugged or silent: "Failed to read", Cable place grey with LAST; read again with the cable in: colours back.
- **Link: Charger and Sink places grey with LAST when stale** (k2/nav-fixes, 2026-11-29; host tests only). With the contract gone (VBUS down, charger asleep, detached) the Charger place (and the Sink place after the sink left) paints its last values grey under a LAST pill; live again brings colours back (a325048a). Back on every ring page going Home could not be reproduced on 489244e0 (QA build was 1.3.0-401); regression test added in the same commit. Validate: unplug the charger on the Link Charger place: grey with LAST; plug in: colours.
- **Twins > Learn wakes a sleeping charger** (k2/nav-fixes, 2026-11-29; host tests only). Steady Rp with VBUS dark and the K2 the sink: OK on Learn wakes it as `pd attach` does and says "Charger asleep. Waking"; inline never wakes, no Rp keeps "No power: add a charger" (4e105a00). Text +216 B vs 489244e0, bss 0. Validate: a charger asleep on the plug, Twins > Learn from device, OK.
- **Lists stop at their ends** (k2/cablewrap, 2026-11-25; host tests and renders only: runs/cablewrap/png/ui_*_r0..3). Saved cables (list and detail) no longer wraps: Up dims on the first cable, Dn on the last (ca4e597d). Ripple settings' four rows stop too, Up dim on Capture, Dn on Trigger (6ad1a089). Text -84 B. Checked and left alone: OK value cycles (Ripple, PD Stress, smoothing, charger-test level), Home decks, the page ring and Share's Prev/Next QR parts wrap on purpose; Cards detail/group and the PD Trigger offer list stop but keep plain Up/Dn. Validate: Saved cables with 2+ cables, Minus on the first and Plus on the last do nothing and the strip dims; same in a cable's detail; Ripple OK, Minus on Capture, Plus x4 to Trigger.
- **QA nits of 1.2.0-419** (k2/uinits2, 2026-11-25; host tests and renders only: runs/uinits2/png/ui_*_r0..3). Link keeps its card through the ring (keep.link_tab; Long Back on Cable, Next, Prev, OK opens Cable) (2b0374f8); Up/Dn dim where nothing moves (Memory, System state, empty Report cards, Black Box with the live row alone, one saved cable, a Charger/Sink sheet that fits) and at the ends of Cards, Black Box and the Spec sheets (a4be4609); charger-test setup lists dim at their ends (e32e9f60); PD limit: Back from a voltage's Max A keeps the voltage, amps as the list showed them (52af3a90); Cable R paints amps kAmp on LIVE, IDLE and LOAD (26eb4cf3). Saved cables wrapped with 2+ cables; fixed: it stops at its ends (ca4e597d). Validate: the QA walk's g03-g06, d14, e09, e18, ct07/ct09, ct20/ct22, l17-l22, m01, s01, c01, n19, f09, cr04. Hardware 2026-11-25 (1.2.0-438-97820ce5; runs/qa-2026-11-25c, runs/reboot-2026-11-25): Link keeps its card, Up/Dn dim on Memory, System state, one-row lists, empty Report cards and Black Box live-only, at Black Box list ends, at the Charger sheet ends and on a Sink sheet that fits; charger-test lists dim at their ends; PD limit Back keeps 12V; Cable R amps cyan on IDLE and LOAD (20 V 1.2 A, 174 mOhm); Ripple settings stop at their ends. Saved cables ends need 2+ cables (one saved), not checked.
- **QA nits of 1.2.0-370** (k2/uinits, 2026-11-25; host tests and renders only: runs/uinits/png/rot0..3). Log and Battery keep their row through the ring (54eded74); Settings > Home boxes strip says Open (0442ce91); kit strip rules: a disabled row's OK label dims, Up dims at the first row and Dn at the last, USB Link stops at its ends (9a5590c7), PD Stress lists too (3f71964b; Ripple settings wrapped its 4 rows; fixed in 6ad1a089); the Share QR encodes once per screenshot instead of once per strip, 240 encodes before (a6e29bd2); the PD limit Fixed note follows the picked limit, e.g. "fixed 5-15V offers, 2A" (c4e3bed7); `pd-limit status` says "limit none" after off (9dcb0d51); `pd status` shows the inline contract as "(observed inline)" (70af4edf); an inline forged frame records TX Inline, not a TX timeout or tx_fail (4f614f8b; a Hard Reset or no IRQ read keeps Timeout, 61309791). "Acks collide" is inferred from the traces (no RX GoodCRC, sink Request ~7.3 ms later); a frame nobody acked looks the same with retries off. Validate: Log OK row 2, Long Back, re-enter: row 2; Share screenshot time (was 18.5 s); `pd status` inline under a limit; Black Box after a limit shows no TX timeout.
- **Ring browse shows no focus** (k2/ringfocus, 2026-11-25; host tests and renders only: runs/ringfocus/png/sheet_rot0..3). A ring page that is browsed, not entered, draws no focused row (no tint, bar, note or 40 px row) and no ActionCell outline (`kit::set_browse`, replaces the muted grey focus); OK lights the remembered row again. Leave/enter repaints the focused row and those below it only (Log 15.6k -> 37.2k body px: the rows below move 14 px). Validate: Tools, Battery, Log, K2 and Link in the ring and entered, all four rotations; scroll K2 down, Long Back, OK: the same row lights.
- **All text literals packed (K2_P) + gate step 8 string guard** (k2/strpack-all, 2026-11-25; host tests only). `tools/check_strings.py` fails on plain text literals outside K2_P, `// k2-plain: <reason>` marks or `tools/check_strings_allow.txt`; byte copiers decode packed text (remote wire text, vendor names, card sheet, footer words, row labels, cable names, QR records). Fixed: packed group_why reasons garbled on the card sheet. Check on the K2: Cards sheet Reason/Why rows, Who's attached footer words, Charger-test Results row labels and chips (cable, refused, needs load), PD trigger identity rows, remote `identity`, cable save names, shell output, `stack_free`; also PD trace rows, USB link text, MSC `STATUS.TXT` and `NATIVE/LIBRARY.TXT`, `k2_remote` diag, FC pill on Home/Detail, SVOOC ceiling and Xiaomi chain notes on cards, Memory page labels, `bootinfo`/`boottrace` lines. Text 708488 -> 706180 B (-2308). Still plain (allowlist): opt-in lab files (twin, PD Stress, loop probe, OPPO probe, selftest, net). UI chunk (dd5e27f8): src/ui + include/k2/ui off the backlog; Fields decode via put_field_buf (Lines D+/D- word, PD trigger state), QR text lines, flag names on Sink rows; check those, Display/Battery/Bench rows and refusal footers on the K2.
- **PD limit: voltage, then its current** (k2/ui-noicons, 2026-11-24; host tests and renders only: runs/ui-pdlimit-va). Fixed, PPS and SPR AVS: OK on a Max V row opens that voltage's Max A list (Max, 1 A up in 0.25 A steps to the offer current, the exact maximum last when off the grid; nothing above the offer); OK commits both, BACK returns to the voltages. Offer current: Fixed that voltage's object, PPS the highest APDO covering it, SPR AVS the 9-15 V field at 15 V and the 15-20 V field at Max; no caps keeps the old ceiling. A stored current over the new offer reads Max. Ceilings now validate at 10 mA (`k2_remote pd-limit` too); labels print exact amps. Validate: 65 W charger (20 V 3.25 A list ends 3A, 3.25A), a 100 W PPS charger, an SPR AVS charger; arm 15V/3.25A and check the forged list and the sink's Request. Hardware 2026-11-24 (077dd1d9, 100 W charger -> K2 inline -> laptop, `k2_remote pd-limit set --fixed`): 15V, 12V (no 12 V offer: the sink took 9 V), 9V, 5V and 9V/2A each forged the list (higher objects at 0 mA, current cut to 2 A) and the laptop re-requested inside it (RDO 0x238320C8 = 9 V 2 A); 20V restored a 20 V contract. The laptop accepts 15 V and below but draws 0 mA there (its own floor, not the limiter). `pd-limit off` leaves the limited contract in place until a replug or a new arm (no reset on off from the shell). Fixed on k2/limfix (7013ecd1, cb187260, ea4fa660; not verified on hardware): off (shell and UI, UI after its confirm) sends the inline Hard Reset whenever the sink still holds a forged list, a give-up or a far-sink attach with no inline latch included; no forged list out, no reset. A seeded re-arm to a limit the charger's list already meets sends that list once. Drain run (sink: a power bank topping up through the K2, per the user): 20V/2A drew at most 1.97 A, 20V/1.25A 1.26 A, 45 W -> 15 V 2.29 A, 30 W -> 9 V 2.96 A (27 W). 20V/3A drew 2.47 A after its arming Hard Reset. UI picker on hardware still to check.
- **No row icons on Tools and Settings** (k2/ui-noicons, 2026-11-24; host renders only: runs/ui-noicons/{before,after}). Tools (incl. the PD limit picker), Settings, Home boxes, Display and USB link rows are marker-less (text at x28, radio rows keep their marker); six unused icons deleted (32 -> 26). Flash -396 B. Validate: Tools, PD limit picker, Settings and its sub-pages in all four rotations; no leftover icon pixels at x8 on scroll.
- **Charger tab: PDP as hero, offer groups** (k2/charger-offers, 2026-11-23; host tests and renders only: runs/charger-offers/png). Who's attached > Charger leads with the rated watts (PDP, else the best offer) and the rows SPR, EPR, PPS, AVS (dim `none` for an absent kind, `15-28V 140W` for AVS); Fixed is renamed SPR, the PD, Ext and EPR rows are folded in. Also fixes the landscape drift of two-colour value tails (`kit::TextRun::dx`). Validate: a bank (SPR + PPS), a 140 W EPR charger (EPR + AVS rows), a PD 2.0 charger and a non-PD charger in rot 0 and 1; the hero equals the charger's rating; no row cut. Overview slice keeps its own best-offer hero.
- **Icons native + stable rail + 4-char titles** (k2/icons-rail; host-tested only, not verified on hardware; renders in runs/icons-rail only). Every icon (`draw_icon`, the Home link compositor, the rail link icon) is a native 12x12 square in all four rotations (a landscape viewport no longer stretches it); 16 of the 32 bitmaps are redrawn, 16 kept (redrawn: bolt, therm, warn, cross, phone, chip, ohm, clock, pc, plug, anon, rotate, keys, info, socket, sand), all centred within 1 px and symmetric where the subject is (round socket with two pins; checked by `tests/test_gen_icons.py`). The telemetry rail stays pinned to the physical bezel in every rotation (`rail_text_dir` matches `panel_text_dir`, `opp_reversed` reverses Left Ccw and Bottom rails, `kit_hot.cpp` `text_rev` keeps horizontal cell text left-to-right): title at the female-port end, three cells toward the male-plug end, and the link icon at the male-plug corner (`kOppSlotLen {54,62,62,62}`, `opp_slot_rect`). Page titles are 4 characters at most from one consteval table (`rail::Title`); the ring masthead is the page's own name (no `n NAME` prefix). Check on hardware: Home, Tools and a rail page in all four rotations (title and link icon stay pinned to the physical bezel ends, icon square and crisp, no cut text); the link icon (none, power, host, shell) is upright on a side rail too (`test_rail_link_icon_upright`).

- **PC-link icon** (k2/shell-toast; host-tested only, not verified on hardware; renders in runs/pc-icon). A 12x12 two-colour icon at the male-plug bezel end of the opposite telemetry rail's last cell (upright on every rail, side rails included; the cell's text centres in the rest, the "D+ " tag loses its space if needed). Home at depth 0 has no rail: the icon sits in the info block's row 1 after the elapsed time (elapsed moved 14 px left, protocol value capped at 14 characters, the armed-limit text drops the current, then the range's unit; left out when a long power-meter notice fills the row). Repainted only on a state change. States: none (no icon), power (VBUS present, not enumerated: socket, `kInk2`), host (`tud_mounted()`, suspended counts as not using: monitor, text ink), shell (host + a CONTROL remote command in the last 5 s, or a charger test / tool run the shell started: hourglass, focus-cyan sand). `pclink::Tracker` (core/pc_link.hpp): aux 4.0 V on / 3.5 V off hysteresis, unknown reading keeps the verdict. `k2_remote state` shows `pc_link: none|power|host|shell` (session part 1 byte 31, 32 bytes; mirrored in k2proto.js, k2_remote.py, k2.html; old firmware reads none). One table `kShellRules` in remote_proto.hpp classifies every command id (static_assert; presses, page, actions, charger-test start/stop, PD/FC and store writes, reboot/DFU are control; reads never). The key strip keeps its full labels. Check on hardware: unplugged = no icon; HID cable to a PC = monitor; a `k2_remote press` = hourglass within a tick, monitor 5 s later; ct_start keeps the hourglass to the end of the run; all four rotations on Home and a rail page. Open: the HID-cable loop shows power (the aux rail is the PD bus); pages that hide the strip (and the Black Box) get no icon; QR pages are not excluded; Log is classified as a read (its `[1]` toggle is not). **HW 2026-12-02 (`1.3.0-776-df715df6`)**: verified `pc_link: "shell"` immediately after `page home` (cyan hourglass icon on `home.png`, `settings.png`, `cards-list.png`, `link-portrait.png`) -> `"host"` 6 s later. Unplugged, `ct_start`, and landscape rotations not tested.
- **Sweep depth** (renamed `Sweep resolution` on the K2 and in the tools, k2/k2-pages 2026-11-29, ids and stored values unchanged; k2/sweep-depth, 2026-11-23; host tests and renders only: runs/sweep-depth/png). Settings row `Sweep depth` (200 mV default,
  100 mV, Phone, 20 mV) sets the charger-test PPS/AVS deep sweeps' step: Phone is 100 mV plus 20 mV points in 6.8-11.0 V and
  14.0-19.0 V (PPS only, once per APDO on the one with the most current); 20 mV every PPS quantum; AVS stays 100 mV; the APDO top is always
  a point. A Fold or Break is stepped back from once (100 then 20 mV points). A steady point closes after 100 ms (was a fixed 500 ms):
  about 520 -> 120 ms a point, 180 ms with an 80 ms slew; kWalkSteadyTimeoutMs stays the ceiling. Review and the Running header name the
  step; the Deep block of the card carries a 2-bit step tail (old cards decode as 100 mV; `sweep_depth` in report_card.py and deep.js);
  the journal meta byte carries it; remote `charger-sweep-depth` (0x5D) and `ct_start.py --sweep-depth 100|200|phone|20`. Commits 
  d47ba035..4ce75d9d. Validate: cycle the row; FH22 PPS 20 V fold found at 200 mV and located by the step-back; Pixel / OnePlus 15 Phone
  windows; share and web-card decode; point time on a steady charger. Open: old byte-based card readers misread about 2 in 8 new
  tailed cards; a sweep span under 6.4 V can have empty one-cell buckets at 200 mV (the viewer shows gaps).
- **Phone low window 6.8-11 V** (k2/phone-window, 2026-11-23; host tests only). The Phone depth's low 20 mV window starts at 6.8 V
  (was 8.0 V): a Pixel 11 Pro charging from flat asked PPS 7.0-9.2 V, 9.6-9.8 V when fuller. +48 points on the 5-11 V APDO.
  Not verified on hardware. Verify: `ct_start.py --sweep-depth phone`, the first 20 mV point is 6.82 V.
- **Huawei/Samsung switch** (k2/ct-huawei-switch; host tests and renders only). Settings row `Huawei/Samsung`, OFF by default, hides FCP, SCP and AFC from the charger test (presets, Custom, plan, step counts, Results); ON is the old behaviour; `ct_start.py --units fcp,scp,afc` (or `charger-units`) still runs them; `k2_remote charger-test view` reports `FCP/SCP/AFC shown|hidden` (view flag bit 15, set = shown; firmware older than this always reads hidden). Check on hardware: fresh K2 shows OFF and the Tests step counts drop, Results has no Huawei/Samsung rows; ON restores them; the choice survives a reboot. Open: no remote setter for Settings toggles; the preset name "Legacy only" now means QC/UFCS/OPPO/vivo while hidden.
- **Cable place: Read e-marker opens the chip details** (k2/cable-read-merge; host tests only). The Chip details row is gone; a good read (immediate or after the passive listen) opens the chip sheet, a failed one opens it too when a cable record is held, with "Failed to read" in the footer; no record stays on Actions. Check on hardware: Cable Actions has no Chip details row; Read e-marker with a cable lands on the sheet; a failed read with a held cable lands on the sheet with the error footer; inline (listen only) does the same after the 5 s window.
- **Zero-wait hot block expansion & cold compaction (Round 1/2)** (`abdaf82e`, 2026-11-24; gate-verified, perf-check pending on hardware). Expanded zero-wait FLASH block (`link.ld`, `K2_HOT_BLOCK_BEGIN..END`) from `83,364 B` to `189,628 B` (`0x08004434..0x080328F0`, `55,056 B` zero-wait headroom below `0x08040000`), pinning UI fonts/icons (`kIconBits`, `font_*`), `pd::Link`/`Passive`/`Limiter`, `lz`, `ctsweep`, `StrBufBase`/`mix`/formatters, `fastcharge`/`dpsniff`/`fctrig::poll`/`battery`/`ripple`, `lcd`/`kit`, bezel helpers (`opp_slot_rect`, `build_opp_cells`), and live page painters (`HomePage`, `ConnectionPage`, `DetailPage`, `LinesPage`, `RipplePage`, `GraphsPage`, `BatteryPage`, `ChargerTestPage::paint_running`). Moved `src/pd/pd_interrogate.cpp`, `src/pd/transcap.cpp`, `src/core/bbpersist.cpp`, and `src/core/rescan.cpp` to `-Oz` `COLD_CXX_SRCS` with only their hot poll entry points pinned in `link.ld`; re-enabled `-Wl,--sort-section=alignment`; moved `k2::mix` and `pd::diag::detail::Out` methods out-of-line (`[[gnu::noinline]]`), table-drove `pd::diag::code_name`, deduplicated `pg::mix_str`, and moved zero-initialized UI/charger-test singletons to `K2_BSS_ZERO`/`K2_BSS_INIT`. Swept 17 additional `COLD_SIZE_FLAGS` candidates (all grew or saved <100 B; documented in `Makefile`). Result vs `0e99a1f0`: `.text` `713,944 -> 712,424 B` (`-1,520 B`), `.bss` `101,720 -> 101,452 B` (`-268 B`), `app_size` `716,704 -> 715,184 B` (`3,664 B` free below `0x080B3000`; `_etext=0x080b1834`), `k2_reset_main` `6872 B`. Validate on hardware: `tools/perf_baseline.json` / selftest benchmarks.
- **PD limiter** (k2/pd-limiter, host-tested only, not verified on hardware; `k2_remote.py pd-limit <watts>|off|status` plus per-tech options, Cmd 0x4E `kLimitArmCfg = 3`). Fits the default image again on k2/limiter-fit (1196 B free below 0x080B3000, see item D under Next up). Hardware test 1
  (2026-11-23, Anker 100W -> K2 -> 55W bank, `pd-limit 10`, replug) failed: a detach switched it off, the trigger wanted the inline
  latch, and arming mid-contract had no list to forge from. Fixed (not re-tested): armed waits (nothing attached, detach, replug
  keep the limit; only `pd-limit off`, EPR, the give-up rules or a reboot end it), it acts on a far sink's Request alone (no inline
  latch), and arming on an attach that already holds a contract (caps, sink Request above P, PS_RDY, quiet line) forges at once from the
  sniffed list. Charger -> K2 -> sink: the sink is sent the charger's own Source_Capabilities, spoken as the source, same PDO count and
  positions. Per-tech Fixed / PPS / SPR-AVS `LimConfig` (`LimTech` per technology: enable/disable, voltage cap, 100 mA current steps;
  PPS Vmax range narrowing e.g. 5-21 -> 5-11 V; SPR AVS 15 V / 20 V voltage ceiling and 100 mA current steps) alongside optional watt cap;
  2-pass `forge_caps` trims trailing unused objects, inserts 0 mA placeholders for non-trailing gaps (since k2/limfix-cut: ends the list at the first object over the limit, no placeholders), and enforces a 100 mA floor on
  mandatory PDO 1 when Fixed is off. Armed by the user; injects after PS_RDY once the line has been quiet `kLimQuietMs` (50 ms) with
  an empty RX FIFO (`!g_rx_nonempty`); the sink's next compliant Request (`request_complies`, checking forged PDO ceilings and
  `GiveBack`) is proof (`Limited`); skips injection (`forge_differs` false) when the real list already matches; re-injects after every
  real Source_Capabilities; a Hard Reset or Soft_Reset within 150 ms of a list counts as a rejection, two disarm it (`ChargerResets` /
  `SinkResets`, skipping `ChargerResets` blame when the sink sent `Get_Source_Cap`); `Injected` timeout (`kLimVerifyMs`) retries via
  `Pending` with advancing `MessageID` skip (`1 + inj_streak % 6`) instead of deadlocking in `Armed`; TX Hard Reset clears `iq().watch()`
  so stale contracts never seed after a reset; an EPR contract or `EPR_Source_Caps` disarms it (SPR only); at most 20 lists per arm.
  Bus-powered Hard Reset survival (`/lim.rec`, `k2::limcomeback`): when bus-powered UI `pd_limit_set` triggers an inline Hard Reset
  (`allow_bus_powered = true`), `/lim.rec` persists `LimConfig` (refuses the reset and arms seeded if save fails), `bootpd::early()`
  re-arms passive limit injection for a 1.5 s bring-up loop when `session::backup_alive()` confirms the short dark, and `Ui::tick()`
  runs a 5 s deferred `limcomeback::consume()` if the K2 stayed up in RAM (cancelled on `off`); `main.cpp` also consumes on ordinary boot.
  Latency: the sink draws at the charger's real contract until the clamp lands (PS_RDY + 50 ms quiet + the sink's Request response time,
  not measured); arming mid-contract with no contract in the sniffer waits for the next real Source_Capabilities. Refused outside
  valid configs or while another feature owns the port (wire refusal byte: BadLimit 1, Busy 2). `Cmd::Stop` does not disarm it.
  UI (`ui_pages.cpp`, `home_model.cpp`, `ui_home.cpp`, `ui_connection_page.cpp`; host-tested only, not verified on hardware): Tools
  "PD limit" per-tech Fixed/PPS/SPR-AVS editor + "Below current" presets, amber `LIM <label>` chip (`lim_label`) on the LINK CHARGER
  slice, Home protocol suffix `PD 9V3A lim...`, and a once-only "Limit off: <why>" result on give-up; `active_caps()` stays the
  charger's real list while the limiter forges. Picker fixes: a level, change of level, or Off on a live contract (inline, far sink seen)
  resets the link first (second OK within 5 s, "OK again: resets link"), then arms unseeded; no reset with nothing attached or only a
  charger. Offers come from the held list when none are live, else a "Reset link" row. The limit stays armed across a detach; the
  per-attach Request and forged-list data clear on detach; the LINK chip is replaced by LAST and the Home suffix is Live-only; held
  offers show grey. A join mid-contract with no Request heard arms without a seed ("No reset: replug to apply"); remote `pd-limit` arm
  stays seeded. Verify on hardware: (1) bus-powered inline Fixed/PPS/AVS cap triggers Hard Reset, survives VBUS cut via `/lim.rec` and
  clamps on re-attach (`[LIM] comeback boot`); (2) self-powered or held-up K2 scrubs `/lim.rec` after 5 s; (3) PPS 5-21 -> 5-11 V and
  SPR AVS 15 V/20 V caps clamp sink Requests (`[LIM]` lines); (4) `active_caps()` still reports the charger's real list.
- **Test layer reads, held data, depth-scaled preset counts** (k2/test-layer-reads: 2d2e9203, bae38bca, 7da8be65, 4e745924, cb4f51b4;
  host-tested only). Opening the Charger or Cable tab starts nothing; the offers come from a Light run with the PD pick, the cable
  from the Cable Actions row. Held data (same charger, same cable): offers stay until a different renegotiation replaces them,
  cable identity, SVIDs and modes until a different identity or SVID set is read; sleep and detach alone clear nothing and grey
  nothing. Empty states "No offers read" / "Tests: Light, PD" and "Not read" / "Actions: Read e-marker". The Tests step preset
  tails count runnable tests plus spec checks at the selected Depth (real plan with caps, nominal SPR list without); Custom
  family rows keep their own ON/OFF/PART counts. Check on hardware: the preset counts change with each Depth press; a fresh
  boot with a charger shows both empty states and K2 sends nothing on tab open (no Rd/VCONN edge on the lines); Light + PD
  fills the Charger tab; sleep and unplug keep both tabs' data; a different charger replaces the offers; inline, Read again
  says "Inline: listens only" and sends nothing. .bss +136 B, text -1936 B vs 82792207 (like-for-like worktree builds); the preset counts alone: .bss +8 B, text +552 B.
- **Light asks, never requests (PD)** (k2/light-caps, 24bff690; verified 2026-11-23 on v1.2.0-192, EPR 140 W charger + EPR cable: only the attach's PDO 1 5 V Request, one EPR_Get_Source_Cap, no EPR entry, offers listed, QC/UFCS 5 V handshakes answered; trace runs/auto-read-hw/trace-light.txt). Light sends no PD Request, not
  even the 5 V one: every PDO / APDO is a listed row, the EPR list is asked once with EPR_Get_Source_Cap in normal mode when PDO 1 is
  EPR-capable (never an EPR entry); the legacy units keep their 5 V handshake rows. Check on an EPR charger and on a PPS charger:
  `pd_trace.py dump` of a Light run shows no Request, the grid lists every offer as LISTED, the card's PD group reads Pass
  (advertised), the footer reads "PD: N listed", the legacy rows read "speaks it" / "no reply"; a non-EPR charger gets no EPR ask.
  Text +32 B, bss 0.
- **Charger-test levels** (k2/ct-level, built and host-tested only). Check on a PD charger with PPS (the Anker IQ4): a
  Light run (Review Level row, or `ct_start.py --level light`) keeps VBUS at 5 V for the whole run (`pd_trace.py dump`:
  no Request above 5 V, `vbus_fast` never above 5.5 V), the grid shows the listed PDOs/APDOs/EPR levels in green as advertised (the Pass look; no Request, no EPR entry, no Mi 6A hunt), legacy listings Noted (grey left bar), the card header reads "Light run"; a Deep run sweeps every PPS and AVS APDO; Medium has no sweep rows.
  Settings > Test level survives a reboot and sets the Review row; `stack_free` in the heartbeat stays above its
  current floor on Review and Results.

- A direct large PPS step-down of a running contract: 21 V to 13 V aborts at the +10 % overvoltage guard
  (`HW_TEST_PROCEDURES.md`, T02).
- Pixel replug behaviour after Identify.
- Self-powered boot (PLUS held): the K2 still died on releasing the key with a charger on the bottom port. The
  current code routes both CC switches in every boot mode, gates every Rd carry-over on a pin mark that only a pinned
  boot writes (a HID-powered K2 stays passive on every reset) and resumes a charger run after a power loss; built and
  host-tested only. Procedures T23 and, as the regression check to run first, T24 in `HW_TEST_PROCEDURES.md`.
- WebHID dashboard in Chrome (Linux hidraw path tested with the Python tools only).
- OPPO VOOC / SVOOC: no handshake seen yet (CHARGER_QUIRKS).
- **SuperVOOC phone responder and the charger-test ceiling stage** (k2/svooc-responder, built and host-tested only).
  The trigger's Phone and Probe profiles answer like a OnePlus 15 (escape timing, moving 0x82 word, every 0x86 reply
  recorded, session past 72 pairs); the charger test can run a `State::Ceiling` step after a VOOC-family pass and show the
  highest 0x86 ceiling the charger kept going under as `SV cap` in Results (`k2_remote.py charger-svooc-cap`,
  `ct_start.py --svooc-cap`). The ceiling is the K2's own ask read from the protocol, never a drawn current. Hardware check:
  OnePlus 120 W charger on USB-A, top port empty, HID enabled; confirm the guards accept the start from a charger-test
  legacy session and read the heartbeat `stack_free`.
  **Parked 2026-11-13 after the hardware check (1.0.1-98-ba258ee7, OnePlus 120 W on USB-A):** the Probe trigger still
  ends at ~3.3 s after the wake (70 pairs) and reached only two asks (1.5 A, 4.0 A), so its "ceiling" is the last ask
  before that stop, not a charger verdict. Every no-load run stops there whatever the replies, while the OP15 draws
  1.2 A by ~2.7 s: most likely the charger ends a session that draws no current (unprovable under the 50 mA guard).
  Open if resumed: the charger-test preflight refuses on USB-A ("load attached, latched by far rd": the A-to-C cable
  latches `InlineCause::FarRd`, which `svooc_run` waives for usb_a but the preflight does not), so the stage never ran;
  the trigger report header still prints "0x86 answer 0x005 / 0x82 constant 0x051" for the Phone and Probe profiles.
  **2026-11-15 (k2/svooc-deep, host-tested):** the stage waits for D+/D- after the family release (it was refused "D+/D-
  busy" 20 ms after the SVOOC pass, inside the engine's 500 ms 0 V hold; `runs/svooc-cap/run1.out`); usb-a mode waived
  the far-Rd / foreign-VBUS inline latch for the run (obsolete: since the latch policy of 2026-11-15 those never latch and
  usb-a is a no-op for the charger test); a quiet adapter ends the stage as "stopped at
  <t>, <A> claimed, <V> max". Open: the fast-charge engine still refuses the VOOC family on any inline reason, so the
  detection row on a USB-A cable can fail "Inline" before the stage is queued.
  **2026-11-15 phase 1b (host-tested):** the hardware run (OnePlus 120 W, C-to-C, `runs/svooc-cap/stream3`) never reached an
  ask: 25 pairs after wake 2 the adapter raised VBUS (4.93 -> 6.90 V), the Link latched inline with cause Rise (no
  contract in the PD-silent session), the Rd went off, the Runner stopped the trigger and the brick dropped VBUS, so the
  run ended "source lost". Fixed: the SuperVOOC trigger counts as the K2's own VBUS in the Link; a Runner-guard abort
  records its own cause ("aborted: sink ..."); a VBUS drop after the stage is recovered with an Rd cycle; the exit line
  logs the run's single `vmax` and says "VBUS gone" instead of "back at 5 V" for a dark output.
  **2026-11-15 phase 2 (host-tested):** levels wired in. Light and Medium stop at the VOOC family's detection and keep its
  ident (`VOOC id 0xAC` in Results, "VOOC family ident 0xAC" in the summaries); the ceiling stage runs at Deep only
  (`with_level`, and the Runner checks the level). The Results words follow the copy rules: "<=11.1V, 10.9A claimed",
  "stopped at 3.3s, <=9.1V, 4.0A claimed". Command 0x59 appends the ident byte; `ct_start.py` sends the mode on every
  deep run (`--svooc-cap` alone means deep) and prints both lines; the web dashboard's run summary reads them too. The
  card is unchanged (its payload is full). Validate: a Light and a Deep run on the OnePlus 120 W (no load) show the ident
  on both and the `SV cap` row on Deep only.
  **2026-11-29 OPPO test (k2/ct-oppo, host-tested only, NOT verified on hardware):** the vendor-mode test of an OPPO /
  OnePlus charger now runs over D+/D- with the cable spoof tied in. Light = detect the ident reply; Medium and Deep =
  detect, then the guarded SuperVOOC trigger up to 11 V / 11 A ask (guards unchanged: 12 V abort, 50 mA limit, no load;
  the sustained-or-not 11 V is a stress-test question, only a fact here). The OPPO units always wear the built-in OnePlus
  cable (id 4, 22D9:6116, 20 V 5 A) on SOP' and the run's choice returns after; the SOP' AUTH challenge (0x22D9A11F) stays
  unanswered and is counted (`emk_spoof::oppo_auth`). Verdict: ident reply pass, frames without an ident fail, silence
  skip; the trigger's top step is never a verdict. Display: the detection unit's chip reads "OPPO: listening" during its frozen Wake + Listen window, the stage's step "OPPO test"
  (phase Trigger), Results `OPPO` fact row ("cable presented, auth unanswered (N), <=11.0V, 10.9A 120W claimed"); phrase
  tokens now wrap at 13 characters (what a grid cell paints; the old 15 cut the `SV cap` words too). Cmd 0x59 reply
  appends `oppo` and `oppo_auth` (14 bytes), shell, summary and web decode them; the card payload is unchanged.
  Hardware check list: (1) the SOP' RX/AUTH counting inside the legacy attach (does the counter move on a OnePlus 120 W,
  and does the count match the unanswered challenges); (2) detect with and without the OPPO identity (does the ident
  reply still arrive, same wake form); (3) Ra under Legacy: the cable identity must not deafen D+/D- (pattern
  `ra-disables-legacy`); (4) extra attaches: the border re-attach of a VOOC unit swaps the identity, count the Rd gaps and
  confirm the charger does not drop VBUS; (5) the user's Tools spoof is restored after the OPPO window; (6) Medium run: the
  trigger reaches the same top step as Deep did before this change.
  **2026-11-29 hardware, OnePlus 120W (1.3.0-545), PARKED:** check (3) fails. With the OnePlus identity on SOP' the brick sends
  the AUTH challenge, gets no answer, Hard Resets every ~1 s and never raises VBUS; VOOC skips "blocked by PD"
  (runs/ct-oppo-hw/medium). Open: run the OPPO units with no Ra / no identity to see whether the brick falls back to D+/D-
  (not yet proven on hardware), then decide whether the identity stays, moves to a short window before the D+/D- session,
  or goes.
- **Inline interrogation** (k2/inline-interrogate, built and host-tested only; `docs/DEVICE_TWIN.md` 9.1, the one inline
  TX exception, `CONNECTION_MATRIX.md` X11). With a device inline behind its charger the K2 hard-resets the link (unless
  a fresh contract was sniffed), asks the device as its source (Discover Identity, Get_Sink_Cap, Get_Sink_Cap_Extended,
  Get_Revision, SVIDs, Modes), hard-resets again and learns a twin. Surfaces: Device twins > Learn (confirm), shell
  `twin learn inline confirm [dry] [name]`, `k2_remote twin learn inline --confirm`, lab `pd interrogate --inline
  --confirm`. Validate (hardware, a phone behind a bench charger, no load, K2 on HID power): (1) `pd interrogate
  --inline --confirm` prints asked / answered per question, both contracts and the run length; (2) `pd_trace.py dump`
  shows two K2 Hard Resets, the questions with the source roles and the expected MessageIDs, the device's answers;
  (3) the phone charges again after the final reset (`state`), `ping` uptime grows through the run (no reboot);
  (4) `twin learn inline --confirm --name X` saves a twin with the identity and sink PDOs; (5) the screen path:
  Learn row -> "Resets the link. Confirm" -> OK -> "Resetting the link" / "Asking the device" -> "Twin learned".
  Open: whether a device with a strict MessageID filter drops the charger's next message after our question.
  Hardware 2026-11-13 (runs/clone-canon2): the Canon behind a PD charger answered no question (cause not proven; the
  vendor messages now go last and every question logs `[IQ] ... Q <step> ...: <who answered>`); behind a laptop the
  source Hard Reset within 3 ms of our first question, so a reset within 150 ms of a question now ends the run at once
  ("Charger resets when asked", no loop). Re-run both setups and read the `Q` lines.
  Laptop recording clone-canon3 (built and host-tested only): the laptop re-sent its capabilities 130 ms after
  Get_Sink_Cap, which now ends the run ("Charger restarts when asked"); only an answer that matches its question
  counts; the TX wait is timed on micros() (was ~11.8 ms blocked); `[IQ]` log words are no longer cut at 12 characters.
- The HID-cable loop probe (Tools > Loop probe): built and host-tested only; the test plan is in `LOOP_PROBE.md`.
- **PD Spec Check** (`K2_PDSPEC=1`, on by default; k2/pd-spec-check; engine, remote protocol and host tools host-tested, the
  page and its Ui binding compile-checked only until the next full test run; `docs/PD_SPEC_CHECK.md`). No-load
  conformance pass: fixed-level pairs up and down, PPS 20 mV steps, PPS and EPR keep-alive timeouts, Hard Reset and detach
  recovery, 21 checks judged against named spec limits, pass / fail / skip and a penalty score (0 = ideal); remote 0x5A,
  `k2_remote pd-spec`, `tools/pd_spec.py`. Since 2026-11-28 it is the Tools > PD Spec page (k2/pdspec-tool, 41 checks in six groups, results on the charger's card in their
  own section; the Deep-run stage of k2/spec-in-deep is retired, see the entry above). Validate
  (hardware, output empty, K2 powered from the PC, a PD charger with PPS on the bottom port, active sink via
  `k2_remote pd attach` before each run): (1) `pd_spec.py run --charger NAME --confirm` twice; `k2_remote ping` uptime covers each run
  (no reboot); every family ends at 5 V (`[PDSPEC] item` lines, VBUS back at 5 V after each); the second run's verdicts
  agree with the first's; (2) a run with only Transitions, BACK on the K2 mid-run -> footer `Stopped`, VBUS at 5 V,
  remaining checks `run stopped` / `not reached`; (3) a K2 powered by the charger is refused (the page: `K2 powered by charger`, START dim); (4) no PPS / no EPR -> those families skip with `no PPS` / `no EPR`; (5) heartbeat `stack_free` not lower
  than before; (6) screenshots of Results and Detail in all four rotations show no clipped text; (7) the saved blobs
  become host fixtures under `tests/fixtures/pdspec/`.
- **PD Stress page** (Tools > PD Stress, k2/pdstress-ui, built and host-tested only; `docs/UI_DESIGN.md` 4.5). Setup
  1/2 (P1..P12 checklist, Cycles, Pace, saved results), Review 2/2 (KvTable + two-press START), Running (48 px VBUS,
  counts, BACK stops), Results (score, clean / issues / skip, one row per sequence, Detail), Save result / Discard into
  the newest-8 store (`/ps/xxxx.psr`). Validate (hardware, output empty, a PD charger on the bottom port, active sink via
  `k2_remote pd-reread`): (1) `k2_remote page pdstress`, screenshot: `1/2 Sequences`, 11 of 12 picked (P9 EPR off),
  footer `11 of 12 picked`; (2) pick only P1 Fixed, Cycles 25 %, Done -> Review shows the charger's top fixed level and
  PPS top (`PD 20V5A PPS 21V` style) and the live Output; (3) OK arms (amber, 5 s bar), wait 5 s -> disarms; OK, OK ->
  Running: `seq 1/1`, the clock counts, VBUS hero follows the steps, `k2_remote ping` uptime grows through the run (no
  reboot), heartbeat `stack_free` not lower than before the run; (4) the run ends on Results, `Score` shown, P1 row
  `clean` or `N issues`; OK on it opens Detail, -/+ turn the two pages; (5) Save result -> footer `Result saved`, Setup
  lists `Result #1`; OK on it reopens the same score; (6) run again, BACK during Running -> `Stopping: back to 5V`,
  VBUS back at 5 V, Results with the remaining rows `not run`, Discard -> nothing new in the saved list; (7) close the
  page during a run and reopen it -> Running, not Setup; (8) on a passive K2 (no contract, charger
  waiting for a sink) START is refused in the footer (`No PD source`, Caution tone) and nothing changes on CC; (9)
  screenshots in all four rotations show no clipped text. Not built: `k2_remote pd-stress saved` (the saved list over the
  remote needs new remote ops; the page is the only reader today).
  Hardware 2026-11-12 (1.0.0-651, Anker IQ4): (1)-(8) pass: P1 at 25 % ran 16 transitions in 21 s, score 0, no reboot,
  stack_free 15,960 -> 15,896 B; save, reopen, discard, close and reopen during a run, BACK -> `Stopping: back to 5V`
  and VBUS 5.11 V, passive START refused with `No PD source` (Caution); (9) host-covered only. Screenshots in
  runs/integ-0312/ps. A re-read's Rd lasts about 15 s, so START must follow `pd-reread` at once. UI notes for review:
  Running has no `seq n/N` line and the right column (Rej / Wait, Out of band, Reboots) shows no values; Results paints
  `0 issues` amber; the focus of the Save result / Discard rows lands in the empty label column; a P1 cancelled at 12 of
  16 transitions reads `clean`; the Tools row on a passive K2 reads `NO PD` in red with a red footer.
- Home 2c and the OK + BACK reboot chord (2026-11-12, built and host-tested only). Validate: Home in all four
  rotations (screenshots; the 1 px row rule at y 136 must show in landscape), Long BACK cycles W -> V -> A and the
  hero survives a reboot, the cards rotate every 5 s with the lower cell 2.5 s behind, a live load shows PEAK and
  DROP + SAG, `stack_free` in the heartbeat; OK + BACK shows the HoldCard at 1 s and reboots at 3 s, a BACK hold
  alone does not reboot.
  Hardware 2026-11-12 (1.0.0-666, Anker IQ4, `pd-reread` for a live 5 V contract): idle, live and LAST render;
  Long BACK cycles W -> V -> A and back (`[UI] home hero=N`, saved) and the A hero survived a reboot; heartbeat
  `stack_free` 14,392 B. Found: LAST froze the session's tail (VBUS 3.323 V mid-decay, protocol `PD 3V` after the
  contract went), fixed by a steady-window snapshot (`home::steady_snapshot`, 500 ms, VBUS within 10 % and the same
  protocol row). A remote press during a screenshot transfer is held until the transfer ends (the screenshot stalls the
  loop), so the shell sequence press, wait, screenshot is the reliable one. Not checked on hardware: rotations, the card
  timing, PEAK / DROP under a load (load testing paused), the OK + BACK chord (`k2_remote press` holds one key).
  Attention on 1.0.0-668 (Anker IQ4, `pd attach`, then `pd request 2 --confirm` and `pd release`, no load): the
  5 -> 9 V and 9 -> 5 V steps each put DROP + SAG in the upper cell with the dot (runs/integ-home/att/hw-sheet2.png);
  no reboot, `stack_free` 13,976 B. A screenshot stalls the loop for about 6.6 s, which Attention reads as Home off
  screen (2 s quiet again), so a step right after a screenshot is learnt, not shown. With no load the DROP card only
  says `need 1A` / `--`, so it marks a VBUS step without showing it: a special case, left as is (user, 2026-11-12).
- The reboot-resume of a charger run after an unplanned VBUS loss on a self-powered K2 (the comeback marker of
  1e3b67b); a host-powered K2 waited forever for stable 5 V on 2026-11-07.
- **HID-cable loop 5 V lock** (k2/loop-lock, built and host-tested only; ARCHITECTURE "HID-cable loop guard"). Certain at
  aux > 5.8 V; suspected ("the rail follows VBUS") when the HID rail and VBUS cross 4 V up within 100 ms of each other,
  or are both already up at boot, with no configured, awake USB host; cleared by VBUS < 1 V with the rail up (a separate
  supply), an empty HID port or an active host for 1 s. Under the lock every raise refuses (PD sink and request entry,
  PD trigger, legacy triggers and scanner, charger test `Reason::Loop`, PD Stress, twin, lab shell), a contract above
  5 V goes to PDO 1, then Hard Reset (600 ms above 6 V), then CC detach (1 s later). Validate at 5 V only, never request
  above 5 V while looped: (1) passive K2, plug charger + loop cable -> `[LOOP] lock suspected ... gap=-1` (or a small
  gap), the Caution footer "HID-cable loop: 5V lock" at once, charger test START refused (Loop), PD trigger above 5 V
  refused, legacy trigger refused; (2) PC on HID with the USB link OFF, then a charger, charger test START -> no lock;
  (3) charger first, then the PC -> no lock; (4) PC on HID + the CUKTECH USB-A auto-off port cycling VBUS -> never a
  lock; (5) PC on HID (link on) + charger -> `state --json` shows `loop.host` true and `loop.locked` false. Logs read
  over the PC afterwards.

## Core platform

| Feature | Status | Hardware | Module | Risk |
|---|---|---|---|---|
| 240 MHz clock tree, HICK fallback | done | verified | `k2::crm` | |
| Layout invariants, flash map | done (gate) | verified | `startup.cpp`, `link.ld`, `flash_map.hpp` | |
| Image size tracking: `tools/size_track.py` snapshots an ELF (symbols, line-table origin per file, DWARF inline records) and diffs two snapshots (functions, clone swaps, inlining state, defined vs originating file, objects; the flash delta reconciles exactly); `make size-track` diffs the build against HEAD's snapshot; `backfill REV` builds a commit in `runs/size-track/wt`; opt-in post-commit hook `make size-hook` | prototype (2026-11-24): snapshot 3 to 10 s, diff under 1 s; same-commit noise +16 B (the `-dirty` version string); a `noinline` on `StrBufBase::view()` read as 379 sites de-inlined, +1440 B | n/a (host tool) | `size_track.py`, `tools/hooks/post-commit` | |
| Pin map, SWJ disabled | done | verified | `k2::pins` | |
| Math selftest behind `K2_SELFTEST` (default 0; pre-release builds only; `make gate K2_SELFTEST=1` -> flash -> `make perf-check`, the perf step says SKIPPED on a default image) | done: text 713156 -> 696948 B (-16208 B, bss unchanged) | n/a (build switch; host-tested) | `math_selftest.cpp`, `shell_hw.cpp`, `perf_gate.py` | |
| ST7789V 240x240 LCD, screenshots | done | verified | `k2::lcd`, `gfx`, `capture` | |
| 4 buttons, long/hold events | done | verified | `buttons`, `ui_events` | |
| Reboot gesture: OK + BACK held 3 s (HoldCard from 1 s, replaces the 5 s BACK hold, 2026-11-12) | done | not verified (host-tested: `test_ui_calc`, `test_ui_pages`) | `RebootChord` (`ui_calc`), `Ui::feed_chord` | |
| Home layout reorg: 48 px hero (drops `font_64`, net `-172 B` flash; centered at `kHeroDigitX=43`, permanent hero flow arrow, `effective_drop_mv` DROP fallback in `7c17e4d8`), side-by-side 24 px sub-heroes, unified `W`/`V`/`A` graph headers (`Max/Peak` in hero, numerical `Max/Peak` or Peak-only in sub-heroes), 3x74 px configurable static/rotating boxes (`PD CHG/SNK`, `ENERGY`, `DROP`, `E-MARKER`, `CC1/2`, `D+/D-`, `BATT`, `LOAD R`, `Off`, `Rotating` excluding pinned + 3 s fading cyan attention border), regular-text sweep window in info row 1, `Settings > Home boxes` & `Tools > PD limit` dedicated radio-list pick-one submenus (`62cb5898`), persisted in `uiprefs` | done, host-tested (`test_home_model`, `test_home_cards`, `test_ui_home`, `test_ui_home_landscape`, `test_ui_pages`, `test_ui_no_truncation`, `test_uiprefs`) | partial (3b9df499 verified on K2; validate polish/DROP/radio pickers on hardware: all 4 rotations, `PD CHG/SNK` PPS fit, 3 s cyan fade, `Settings > Home boxes` reboot persistence) | `ui_home`, `home_cards`, `home_model`, `home_cell`, `ui_pages`, `uiprefs` | PASSIVE |
| INA226/228/237 power monitor | done | verified (INA226) | `k2::power_monitor` | PASSIVE |
| 7-channel ADC1 + DMA1, temperature | done | verified | `k2::adc` | PASSIVE |
| Ripple capture on PA1 | done | not verified | `k2::adc`, `capture` | PASSIVE |
| Fault handler with `[FAULT]` log | done | not verified | `k2::fault` | |
| Reset-cause log, PD session record in BKP | done | verified | `session`, `session_store` | |
| Self-powered boot (PLUS / OK held) | partial: `bootmode`, `SELF-PWR` chip, both CC switches closed, automatic reboot-resume in every power mode with a 3-reboot budget per unit (`/jr`), bus-powered detection (`power_source`, host-tested only) | not verified (T23) | `bootmode` | |
| Boot-info (what a key-mode boot decided, readable after the fact): remote `bootinfo` (0x35), LCD QR screen, SWITCHES0 read back at ~50 ms / ~600 ms / ~3 s | done: K2B1 text (firmware identity first, same strings as PING), first-seconds power samples, a `qrshare` BootInfo QR code (QR_SHARE.md) plus three text lines once PLUS / OK has been held 3 s from the plug-in (kept 30 s after release; a shorter press goes straight to the UI), Source_Capabilities log block rate-limited to one per 10 s per source | not verified (built and host-tested only) | `bootinfo`, `bootscreen`, `qr`, `qrshare`, `qrview` | PASSIVE |
| QR share (long OK on a saved cable, the Connection Source tab, a report card, the charger test Results): the record as one to four QR codes with a `K2:<tag><schema>:<base45>` text, decoded by `tools/k2_qr.py` | done: frame, record builders, share view in all rotations, host decoder, golden vectors (QR_SHARE.md) | not verified (built and host-tested only; phone scan and encode time at version 10 to 12 not measured on the device) | `qrshare`, `qrshare_records`, `qrview`, `ui_share` | PASSIVE |
| Backlight strobe alarm on PA8 | blocked: backlight is plain GPIO PB7, not PA8 | n/a | | |

## USB, remote, flash

| Feature | Status | Hardware | Notes |
|---|---|---|---|
| HID log + remote channel | done | verified | off by default; Settings > USB Link; left port needs a C-to-A cable |
| USB link modes (HID, WebUSB, HID+WebUSB, HID+Network) | done | verified | runtime, kept in /usb.cfg on the littlefs volume, applied on replug; PMA budget in ARCHITECTURE |
| CDC-NCM network, DHCP, HTTP dashboard | done, off by default | verified | lwIP + TinyUSB; `192.168.7.1`; compiled only with `K2_NET=1` (default build frees ~8 KB RAM and ~70 KB flash); the gate builds the variant |
| Hands-free DFU flasher (`--auto-dfu`), `.k2` packer | done | verified | MINUS at plug-in is the fallback |
| Remote protocol and `tools/k2_remote.py` | done | verified | |
| WebHID dashboard (`tools/web`) | done | not verified in Chrome | |
| WebUSB transport (vendor interface, `K2_WEBUSB=1`) | prototype, off by default | built only, needs hardware | replaces the HID remote channel; firmware, `k2_usb.py` (pyusb), `k2proto.js` + dashboard; modes WebUSB / +Shell (no HID) and the HID+WebUSB fallback. Android Chrome via OTG verified by the user 2026-11-29 (1.3.0-590). Validate: desktop Chrome on Linux (udev rule), Windows WinUSB binding, ZLP-tolerant reads, DFU_ENTER over the vendor pipe |
| `make smoke` hardware test | done | verified | writes `build/smoke/<hash>/` |

## Charger test

| Feature | Status | Hardware | Module |
|---|---|---|---|
| Test units: legacy first in one PD-silent attach, then PD, then the low programmable rows (CHARGER_TEST_FLOW) | done | verified | `chargertest`, `ui_charger_test` |
| Report cards, Results view, QR readout (card format versions in QR_SHARE.md) | done | verified (cards); QR phone scan not verified | `chargertest`, `qrshare_records`, `ui_share` |
| Reboot-resume journal (`/jr`) | done | partial: see Not verified | `session_store` |
| ~~The 6 A hunt rows report "not unlocked" instead of failing when the source never offered 6 A~~ replaced 2026-11-18 by the Xiaomi unit (next row) | retired | - | `chargertest` |
| Xiaomi unit: the 0x2717 chain row, the before/after list diff, one row per unlocked mode named by watts ("Mi 55W"), "cable limit" skips, a Xiaomi section in the card block (format 12) and on the device card (CHARGER_TEST_FLOW "Xiaomi unit") | done | not verified (host-tested on the 20K, FH22 and CUKTECH 120 W lists) | `chargertest`, `mi_unlock`, `report_card_deep`, `ui_cards` |
| Test levels: Light (what is advertised, VBUS stays at 5 V), Medium (default, no deep sweeps), Deep (+ PPS and AVS deep sweeps); Review Level row, Settings > Test level, `charger-level` (0x5B), `ct_start.py --level`, level on the card and in the QR record; the Noted verdict for what a Light run did not measure | done | not verified | `chargertest`, `ui_charger_test`, `kit` |
| Idle power: backlight PWM (PB7), Active -> Dim -> Off with VBUS stopping at Dim, panel sleep, low AHB clock in Off, Settings > Display, remote 0x37 (`k2_remote.py power`) | done, host-tested (`test_idle`, `test_idle_cfg`, `test_ui_display`) | not verified. Validate: a brightness step changes the K2's own draw on the meter (PB7 timer mapping is inferred); Off with nothing attached falls well under the warm 0.52 W; USB and `k2_remote` still answer after the low clock; the wake press does nothing else | `idle`, `idle_cfg`, `idle_hw`, `lcd`, `crm`, `ui_display` |
| A Legacy row waits through a source output restart (up to 10 s) instead of failing it | done | not verified | `chargertest` |
| Vendor database: 271 USB-IF-verified VIDs (`tools/vendors.csv`, shortenings of the USB-IF registrant, no PIDs) feed one packed table (`pd::vendor_find`/`vendor_name`, `vendor_table.hpp`), the report-card auto name ("Anker 100W"), cable e-marker names, the PD page and twin auto names; mirrored in `docs/site/r/vendors.js` and `tools/report_card.py`; `tools/gen_vendors.py --check` keeps all three in step (`test_vendors.py`). Chip/cable/PSU makers are weak: a charger's own manufacturer text wins. +1.1 KB text (09d0020d, 0b770bd4, 91866fc4, 42233d9f); +106 cable-maker rows, +1.1 KB text (+0.16 %). k2/vendor-pack (541881ea, ad8e3fc3): names packed 6 bits per symbol (a-z 0-9 space - _ .), up to 16 characters, shown in capitals on the K2, the card tool and the results page (typed names keep their case); `pd::vendor_find` returns a `VendorName` value (no pointer into the pool); auto names trim the brand, never the watts or ordinal; +84 B text; 7 of the 21 ten-char names restored to full spelling; the identity line cap is its real 32 cells (names of 9-10 chars used to run past it). The Charger line drops a name wider than 8 chars whole (ID shown), the Sink head shows names up to 14. `test_pd_sink_oppo` (needs `K2_OPPO_PROBE=1`) and `world_sim` (HostPin) do not build in a plain host run, unrelated | done | not verified (host tests only; read the Identify card, the Source/Sink/Cable heads and the Charger Test card on the K2) | `pd`, `chargertest`, `emname` |

## USB-PD

| Feature | Status | Hardware | Module | Risk |
|---|---|---|---|---|
| FUSB302 init, CC orientation, FIFO receive | done | verified | `k2::fusb302`, `pd_phy` | |
| Passive sniffing, Source_Cap decode (Fixed, PPS, AVS, EPR) | done | verified | `k2::pd`, `pd_engine`, `pd_passive` | PASSIVE |
| Extended messages, VDMs, SVID table | done | verified | `pd_ext`, `pd_vdm` | PASSIVE |
| Attach/detach, inline-load detection and guard | done | verified | `pd_link`, `link`, `link_guard` | |
| PD trigger (Request, PPS/AVS voltage, voltage-cap safety) | done | verified (lone charger) | `pd_sink` | HV |
| PD limiter: forged Source_Capabilities clamped to P, inline | done (shell + Tools/LINK/Home UI, UI not verified on hardware) | verified 2026-11-23: Anker 100W -> K2 -> Xiaomi 55W bank, `pd-limit 10` mid-contract: 6 clamped PDOs sent, bank re-requested PDO3 15 V 0.66 A (9.9 W) 9 ms later, charger Accept + PS_RDY, no reset (runs/link-ui-2026-11-23/limiter2) | `pd_limiter`, `fusb302` | inline TX |
| PPS step-down of a running contract | done | partial: small steps verified, a direct 21 V to 13 V step aborts at the +10 % guard | `pd_sink` | HV |
| PD Spec Check: no-load conformance of the attached charger, 41 checks in six groups against named spec limits, results on the charger's card (`docs/PD_SPEC_CHECK.md`); Tools > PD Spec, off the Deep preset | done (`K2_PDSPEC=1`, default) | not verified (engine, protocol, tools, page and card section host-tested; see Not verified) | `k2::pdspec`, `PdSpecSession`, `specsec` | HV |
| Identify (identity, SVIDs, modes, sink caps) | done (an action of the Connection page) | verified (Pixel) | `pd_identify` | |
| Connection page (`6 LINK`, reworked 2026-11-22) & `7 TOOLS` menu (`k2/link-ui-polish`): 10-stop ring (`1 HOME`..`6 LINK`..`7 TOOLS`..`10 K2`) with full-height 3-slice Overview (`CHARGER` / `CABLE` / `SINK`, consistent `W` hero + `W`/`V`/`A` including live inline power when attached mid-session, Direct Slice Focus, no permanent footer, provenance chips, bottleneck highlight, Cable `mΩ`) -> Slice Actions (merged `Read again` into pinned top `Reset & re-read` section handling mid-session inline 2-press Hard Reset, standalone K2-owned sink Hard Reset, and passive rescan + survey) -> Spec sheet; restored `7 TOOLS` (`Menu::Tools`, wire-ID compatible) with `Request voltage` and `Fast charge` moved to the top; backed by 800 ms offer settle gate + high-water offer latch (`pd_held`) and 600 ms debounced port sense | done (host tests & ARM `-Werror` build green) | not verified on hardware | `ui_connection_page`, `ui_connection`, `ui_ring`, `ui_tools`, `ui_pages`, `pd_held`, `held` | inline Hard Reset (2-press confirm, refused when bus-powered); follow-ups on `k2/link-source-tag` (not verified on hardware): S/P provenance letter fce4c350, no SELF with an inline phone e873a4ef, a new attach drops the last session a4331da9, stale slices with a LAST pill fdd119a8, PD3.x chip bdc9e463; 2026-11-23: the S/P letter and the LIVE/INLINE chips are dropped from the Overview (exceptions only, data and remote keep the source) |
| Pixel replug after Identify | open | not verified | `pd_link`, `pd_identify` | |
| Apple Discover Identity, 43-entry PID table | done | not verified | `pd_vdm` | PASSIVE |
| Apple charger readout, lab-only `apple-read` op (armed SVID 0x05AC modes, directory + string reads; maker/product/fw/hw/0x90/serial on Source tab, in `k2_remote apple-read` and `--json state source.apple`; off by default, refused inline/no-contract/not-partner) | fixed in a2ac534, hardware check pending | not verified (host tests only, red first in e37bc33) | `pd_apple_readout`, `apple_read` | PASSIVE |
| Rescan and CC choice | done | verified | `pd_rescan`, `pd_ccscan` | |
| Link summary (USB4/TBT/DP from sniffed PD, the `USB` and `Alt` rows) | done | not verified | `usblink` | PASSIVE |
| "AI..." charger recognition widget | done | not verified | `fastcharge_classify`, `ai_recog` | PASSIVE |
| "PD Compat." toggle | planned | n/a | | |
| SPR AVS 9-20 V requests | partial (request fields exist, no UI) | not verified | `pd_sink` | HV |
| Apple battery level and model, charger serial | planned | n/a | `pd_vdm` | PASSIVE |
| Xiaomi Mi Turbo auth replies | partial: observation only | n/a | `pd_vdm` | HV |
| UFCS 7-DO handshake and frames | handshake, Ping, Get_Output_Capabilities and Request/Accept hardware-verified on a Baseus FH22 charger (2026-11-07), with Power_Ready, keep-alive and the 5/9/11 V levels; a 20 V 3 A contract on a CUKTECH 10 charger; not yet seen on a source: Refuse, NCK, the source's own Ping | n/a | `ufcs` | HV |

## Cables

| Feature | Status | Hardware | Module | Risk |
|---|---|---|---|---|
| E-marker read (VCONN mode, sniff mode) | done | verified | `pd_emarker_plan`, `fusb302` | VCONN 5 V on CC |
| Full cable identity read (k2/cable-full-id): after SOP' Discover Identity, Discover SVIDs and Discover Modes per SVID, and on an active cable the SOP'' identity, SVIDs and modes (best effort); decoded: active VDO 2 extras (U3 power, optical / retimer, hub hops, asym), TBT3 cable mode, DP cable capabilities, other SVIDs raw hex. RAM only (88 B), runs only from the Cable Actions row (opening the tab reads nothing, k2/test-layer-reads) and stays until a different identity or SVID set is read (same cable), not cleared by sleep or detach; shown as more Cable tab rows (scrolls), `k2_remote emarker` / web (GET_EMARKER parts 3 and 4). Not in the saved record, QR or JSON (a format change, left for a decision) | partial (c443b46f, c3496a89, 4b2fcfb6, b8b9ea95) | not verified on hardware (host tests with a fake FUSB302 only; needs a TBT3 / USB4 cable and an active cable) | `cable_full`, `emk_learn`, `fusb302`, `ui_connection_page`, `remote_proto` | VCONN 5 V on CC, as the e-marker read |
| ~~Automatic reads on opening a tab~~ (k2/cable-full-id) removed (k2/test-layer-reads, bae38bca): opening the Charger or Cable tab starts nothing; the offers come from a Light run with the PD pick (the test layer), the cable from the Cable Actions row. Held offers and cable data stay for the same charger and cable (7da8be65). The manual rows keep the inline rule: with the latch set nothing is sent (Read again says "Inline: listens only", the cable read only listens). RAM only | partial (4e47727f, f7917f25, 64891d11, e5ad3108, a96deea4, 798a85f9, def8c130, b4de0174, bae38bca) | not verified on hardware (host tests with a fake FUSB302 only) | `pd_offers`, `offers_read`, `ui_connection_page`, `fusb302` | Rd on a source's CC when no contract is held; VCONN 5 V on the cable read |
| Apple cable 6-chunk reader | done | not verified | `pd_engine` | |
| Record codec (`emrec`), JSON (`emjson`), names (`emname`) | done | verified | `emrec`, `emjson`, `emname` | |
| Cable library, 140 entries (/emk files) | done | verified | `emlib`, `flash_map.hpp` | **FLASH** |
| Save, list, rename, delete (device, remote) | done | verified | `emlib`, `ui_emarker` | **FLASH** |
| Spoof (answer SOP' with a saved cable) | done; refused while a sink is inline | verified on the top plug (2026-11-06) | `emk_spoof` | HV (a faked 5 A / 50 V cable) |
| Spoof quirk table, K2E2 clones, `emarker learn` (power a real cable, replay DI / SVIDs / Modes / seeded vendor commands, record the replies) | done | not verified (host tests only) | `emk_quirk`, `emk_learn`, `emk_learn_hw` | PASSIVE (cable in the bottom port, no charger) |
| Lab OPPO / OnePlus probe, **built only with `K2_OPPO_PROBE=1`** (default off: with the flag off the image is the one without it and 0x4D answers UnknownCmd; host tests `make test K2_OPPO_PROBE=1`) (`k2_remote pd oppo-probe [--skip-swap] [--steps mask] [--auth-words HEX x4] [--repeat N]`, then `pd oppo-power MV [MA] --confirm`): on a 5 V contract the sink sends its own DR_Swap (becomes DFP; Reject / Wait / Not_Supported keep UFP and the VDMs still go out), AUTH (structured cmd 31 + 4 host-drawn words, the answer recorded, never verified), POWER and EXAPDO (unstructured cmd 1 / 2, last word decoded: imax / vmax, "extra PPS current"), DR_Swap back, Get_Source_Cap with the caps diff; one message at a time, never while an AMS waits for its answer; hard reset / soft reset / detach end it and restore UFP. `oppo-power` asks only a point the list in force advertises | done | not verified (host tests only); planned run: OnePlus 120 W brick on the top plug, genuine cable dangling in the bottom port, spoof off, with and without `--skip-swap`, then with the cable unplugged | `oppo_probe`, `pd_sink`, `fusb302`, `remote` | ACTIVE sink at 5 V (no load); `oppo-power` above 5 V needs --confirm |
| Lab EEPROM dump, **`K2_EEPROM_READ`** (default 1; 0 = UnknownCmd) (`k2_remote debug eeprom probe`, `debug eeprom dump --out FILE [--size N]`): read-only 24Cxx at 0x50..0x57 on either I2C bus, probe + addressing guess + chunked dump, prints 0x000..0x0FF and 0x400..0x40F; plus `debug eeprom cal-clear --expect HEX24 --yes` (**`K2_EEPROM_CAL_CLEAR`**, default 0, lab build only): compare-and-swap zeroing of the 12 calibration trim bytes 0x04..0x0F of the 24C16 on the INA bus, nothing else can be written | done | not verified (host tests only): needs the board's EEPROM bus and width confirmed | `eeprom`, `i2c`, `remote` | passive; no VBUS, no load |
| Lab listen attach (`k2_remote lab listen-attach --secs 10 --port bottom`, then `k2_stream timeline`): forced detach first (Rd off until VBUS < 0.8 V or 1.5 s; `--no-detach` skips it), then Rd on, Auto-CRC off, passive receive of SOP / SOP' / SOP'', never transmits; hears what a brick says to its own cable (SOP' Discover Identity, the OPPO command 31 challenge and the cable's answer) | done | not verified: the first version (Rd blink, no detach) heard 0 frames in 15 s on the OnePlus 120 W brick (VBUS stayed 5.27 V, 2026-11-18); the detach version is host-tested only | `pd_listen`, `fusb302`, `remote` | PASSIVE (charger in the bottom or top port, no load) |

## Black Box

| Feature | Status | Hardware | Module |
|---|---|---|---|
| RAM ring of raw PD/FUSB302 records, remote command 0x70, `tools/pd_trace.py` | done | verified | `pdtrace`, `pdtrace_link` |
| Trigger-frozen captures (contract change, hard reset, VBUS dip, detach) | done | verified | `pdtrace` |
| Captures as /bb files (32, oldest evicted), LZ4, written when the link is quiet | done | verified | `bbstore`, `bbpersist`, `lz` |
| Device viewer (Tools > Black Box) | done | verified | `ui_blackbox`, `pdtrace_view` |
| Black Box saves deferred inside a charger test: rare kinds budgeted (`kRareBudget` 2 per run), waiting captures kept in their RAM slots, overflow counted (`drop=` / `defer=` in `[BB]`), one write per idle poll after the run (ARCHITECTURE "Flash writes during a charger test") | done, host-tested (`tests/test_run_writes.cpp`: 21 erases inside a 39-row run before, 2 now) | not verified. Validate: (1) a full charger-test run on a source that resets or refuses often (Xiaomi 6 A, FH22) with `tools/loop_survey.py` running: no PD-service gap over the 25 ms answer window inside the run beyond the journal's own writes, and at most two `[BB] ... held=1` saves (the rare ones) between START and the end of Releasing; (2) the `[BB] saves=... drop=N defer=M` lines land after Releasing, one per `poll()` pass, and `pd_trace.py captures` then lists the kept captures; (3) a run that ends by cancel or an unsafe exit flushes the same way | `bbpersist`, `pdtrace` |
| Diagnosis: ranked Fail / Warn / Info findings per attach session, passive (`pd_trace.py diagnose`, Cmd 0x72, shell `diag`) | done | not verified | `diag`, `diag_live`, `diag_wire` |
| Diagnosis on screen: Tools > PD diagnosis, Home row 1 `Diag <word>`, Who's attached Source footer | done | not verified | `diag_screen`, `ui_diagnosis`, `home_model` |
| WebHID timeline viewer | planned | n/a | |

## Transition capture

| Feature | Status | Hardware | Module |
|---|---|---|---|
| ~1 kHz VBUS + CC1/CC2 ring (1.92 s) with PD markers, INA226 fast mode | done | not verified | `transcap`, `power_monitor`, `adc` |
| Charger test arms before non-5 V steps, keeps the capture of a failed step (debug ring since bdb21ce1, newest 8 indexed) | done | not verified | `ui_charger_test`, `transcap_store` |
| Remote 0x71, `k2_remote.py transcap`, `pd_trace.py transition` (CSV, PNG) | done | not verified | `remote`, `tools/transcap.py` |
| VBUS range trace on the failed step's detail screen | done | not verified | `ui_charger_test`, `ui_widgets` |
| Freeze at every PD hold start (CT, PD Spec), last capture kept until the next arm, 38 B status with run/step/seq tag (84eed514) | done | not verified | `transcap`, `ui_charger_test`, `ui_pdspec`, `remote` |

## Fast-charge protocols

Per-charger results are in `CHARGER_QUIRKS.md`.

| Feature | Status | Hardware | Module | Risk |
|---|---|---|---|---|
| D+/D- drive and read primitives | done | verified | `dpdm` | HV |
| Passive classifier | done | verified | `fastcharge_classify` | PASSIVE |
| QC 2.0 / 3.0 / 3+ trigger | done | verified (QC 2.0, QC 3.0 continuous and Class B; QC 3+ 5 V only) | `qc`, `fctrig` | HV |
| Samsung AFC | done | verified (9 V) | `afc` | HV |
| Huawei FCP / SCP | done | verified | `accp`, `uart2` | HV |
| OPPO VOOC / Warp | done; stays "needs load": the PA8 burst was reproduced (`k2::load`) but draws no current, so the adapter clock is still missing. Follow-ups: a rising-edge clock input on PB0/EXTI0 (PA7 and PB0 both floating), and a passive phone sniff (`lab sniff arm`, `tools/vooc_edges.py`) | not verified | `vooc`, `load`, `dpsniff` | HV |
| One-click auto detector (FCP/SCP/AFC/QC2/QC3/VOOC/QC3+) | done; guard rechecked through reset phases | not verified | `fc_scan`, `fc_engine` | HV (up to 9 V) |
| Trigger safety rules | done | n/a (host tests) | `fc_safety` | |

## Removed

- **K2 DRIVE mass storage** (1.4, 9b037db8; user: never used). The USB Link modes lose Drive; a stored Drive mode
  boots as HID + shell and the record is rewritten. The saved log stays reachable: `k2_remote.py store read-log`
  (STORE op 8) and the web K2 page's SAVED LOG button (6482ddb5).
- **Cable R, the passive cable resistance meter** (1.4, a9d57286; user: drop). Page, Kelvin mode, remote CABLE_R 0x50
  (reserved, answers UnknownCmd), web panel, the rail R estimate (slot shows PK A now), the Connection R chip and the
  two-point Home drop (DROP is sag-only). The e-marker read stays.

## Ideas not started (FEATURE_PROTOTYPES)

All need the PD TX path (done) and are **HV**: P1 smart charge limiter, P2 programmable eFuse, P3 CC/CV bench
supply via PPS/AVS, P4 charger profiler, P5 e-marker booster. Cut-off actuators (CC open, hard reset, 5 V drop)
are the shared first step. P6 (cable resistance) was dropped in 1.4 (see Removed).

## Next up, in order

A. **CUKTECH 10 / 120 W: Xiaomi 6 A mode.** It advertises PDP 120 W but offers 20 V 3 A per port, and sends
   Xiaomi (SVID 0x2717) VDMs at every attach. Goals:
   - reach and verify **20 V 6 A** (120 W) and **11 V 6 A** (PPS, 66 W);
   - work out what unlocks them: Mi Turbo VDM auth ("Xiaomi Mi Turbo auth replies" above, observation only so far)
     and/or a 6 A cable identity;
   - make the charger test's 6 A hunt rows report it. Done in code: a row sends its 6 A only against a list that
     advertises it, and a source that never listed SVID 0x2717 drops the rows quietly. A hunt the source refused or
     never answered reads "not unlocked" (a skip) unless the chain finished and a read 5 A cable was in place, then
     it stays a FAIL (Reason::NotUnlocked = 38, detail 155 no OEM chain / 156 chain unfinished / 157 cable not proven
     above 3 A / 158 spoofed 5 A identity not accepted by the vendor / 159 answered by a source Hard Reset). Not yet
     verified on the CUKTECH (6 A cable and 3 A cable).
B. **USB identity detection:**
   - Discover Identity (SOP) product types and VDOs;
   - USB data capability / version (UFP/DFP VDO highest speed, USB4/TBT);
   - Alt modes (Discover SVIDs/Modes: DisplayPort, Thunderbolt, vendor);
   - present it as one partner-identity view.
   - **Presentation built:** the Connection page with Source / Cable / Sink tabs, an Actions pop-up (Refresh,
     Share, Read cable, Save cable, Spoof as..., Saved cables, Identify), vendor protocol names from known SVIDs,
     and port-aware empty states from the passive `raguard::classify` topology (top plug / via cable; which side
     the ADC taps is unproven). Still open: reading Discover Identity / SVIDs for more partners, USB4/TBT detail,
     and a hardware pass of the page.
C. Small follow-ups from 2026-11-05:
   - card cable block should reflect a passing EPR step;
   - the CC scan treats an Ra-level line (0.2-0.8 V at 3 A Rp) as active_cc and puts Rd on the cable's line;
   - SPI clock DIV4/DIV2 plus a faster page tick (front A, device check).
D. **Remaining flash compaction levers (`2,380 B` free below `0x080B3000` after `0a0dc5d7` + `pd::BatteryStatus` `.data -> .bss`):**
   - Done (`0a0dc5d7`, `-1,116 B`): moved `log_pdo`, `log_epr_info`, `log_ext`, `log_cable` out of `-Os` `src/drivers/fusb302.cpp` into `-Oz` `src/drivers/fusb302_cold.cpp`; marked multi-inlined non-hot helpers `[[gnu::noinline]]` (`steady_pair`, `udiv64_by_u16`, `exti_off`, `Runner::busy`, `ctcable::Choice::operator==`, `shell_hw::Line::Line`); added `K2_BSS_ZERO`/`K2_BSS_INIT` on `ufcs::Prober::res_` and `report_card::Store`.
   - Done (`pd::BatteryStatus::charging = 0`, `-1,568 B`): moved `g_engine` (`1,412 B`) and `g_ident_ext` (`144 B`) out of flash-backed `.data` (`2,448 -> 892 B`) into `.bss`.
   - Lever B (open): trim remaining startup `memset`s and zero-init constructors in `_sub_I_65535_0.0` (`~2.0 KB`).
   - Lever C (open): cold factoring in the largest `-Oz` UI/test files (`src/ui/ui_charger_test.cpp` `32.5 KB`, `src/chargertest/charger_test.cpp` `32.8 KB`, `src/ui/ui_connection_page.cpp` `26.0 KB`, `src/ui/ui_pages.cpp` `21.9 KB`).

Older list:

1. Self-powered boot: run T24 (HID-powered boot stays passive) and then T23 (`HW_TEST_PROCEDURES.md`) to check the CC routing fix and the automatic resume (parts G and H cover the bus-powered A-port run and the reboot budget).
2. Hardware-verify the Not verified list above, starting with the direct PPS step-down.
3. Apple battery/serial readers and the "PD Compat." toggle (flash-backed settings need a storage decision).
4. Shorten `make gate`: the test suite is the long part (a cold run takes about 10 minutes in CI; incremental local runs are much faster).

## Parked: unlock the extended 224 KB SRAM

The AT32F403A has 224 KB SRAM; the default EOPB0 option byte maps 96 KB (the rest serves as the zero-wait flash
area). The linker and gate use 96 KB (`RAM_TOP` 0x20018000). After the RAM audit (Net/Drive overlay) the stack has
~12.8 KB free, so the extra 128 KB is not needed yet.

Before doing it: confirm on a spare device the EOPB0 encoding and the zero-wait size per setting; confirm the
bootloader and DFU still work with the extended map (its RAM use and option-byte handling); write a tool that
changes only EOPB0 and preserves read protection (FAP) and the user bytes, with a recovery plan. One write, with the
owner present. Use cases that would justify it: a longer Black Box ring, bigger screenshot strips.

