# USB, remote control and screenshots

The USB link modes, the HID / WebUSB / CDC / NCM transports, the remote protocol, DFU entry, screenshots, the host
client and the web dashboard. The code overview is [ARCHITECTURE.md](ARCHITECTURE.md); the USB hardware facts
(endpoints, packet memory) are in [hardware/K2.md](../hardware/K2.md) section 12.

## USB and logging path

- One build switch, `K2_NET` (Makefile, default `0`, `include/k2/core/build_config.h`): the stored USB link setting (`k2/drivers/usbcfg.hpp`, /usb.cfg, Settings -> USB Link, applied on replug) selects the descriptors at boot: off, HID, WebUSB, HID+WebUSB, and, only in a `make K2_NET=1` build, HID+Net. The default build has no network: lwIP, TinyUSB's NCM class, `net.cpp`, `http_server.cpp`, the DHCP server and the embedded dashboard are not compiled, which frees about 8 KB of the overlay (see the RAM map) and about 70 KB of flash. A stored config that asks for Net is normalized to off with a `[USBCFG] net not built` log line (the record stays on flash, so a later K2_NET=1 build honours it), and the USB Link page has no Network row. The web dashboard (`tools/web`) and the `/api/*` bridge below need `make docker-build K2_NET=1`. `make gate` builds that variant too, in `build-net/`, so it cannot rot; WebHID and the CDC shell are unaffected.
- `usb_descriptors.cpp`: VID 0x0716 / PID 0x5060, HID interface 0 with 64-byte IN and OUT reports on EP1 (the logger protocol the host tools expect). `tests/test_usb_desc_hidonly.cpp` compares the HID bytes with golden bytes captured from the pre-MSC build and checks that no mode has a mass-storage interface (the drive was removed in 1.4). Net appends a CDC-NCM function (IAD, interfaces 1 and 2, notification EP2 IN 0x82 16 B, data EP3 OUT 0x03 / IN 0x83 64 B) and changes the device class to EF/02/01; strings 4 (name) and 5 (MAC) exist only in this mode (`tests/test_usb_desc_net.cpp`). All of the Net descriptor code is under `#if K2_NET`; the host tests build it (`HOST_K2_NET = 1`) and `tests/test_usb_desc_nonet.cpp` checks the K2_NET=0 descriptors.
- Why NCM (and not RNDIS+ECM): Linux `cdc_ncm`, macOS and Windows 11 `usbncm.sys` bind to one NCM configuration with no BOS / MS OS 2.0 descriptor, no vendor request and no INF. RNDIS+ECM covers Windows 10 as well but needs two configurations and the BOS machinery. Windows 10 is the price.
- Network mode (K2_NET=1 builds only): the host gets 192.168.7.2 by DHCP (server 192.168.7.1, no router, no DNS, mDNS skipped: it needs IGMP). Port 80 serves the dashboard (gzip, in flash) and `/api/state`, `/api/pdos`, `/api/ping`, `/api/cables`, `/api/press`, `/api/blackbox`, `/api/fc`, `/api/pd/*`, `/api/screenshot.bmp` and the `/api/frame?hex=` bridge to the remote dispatcher. Every POST needs an `X-K2: 1` header (a cross-site form cannot set it); calls that change VBUS also need `confirm=1`, and the shared dispatcher keeps its own confirm rules. The page uses the HTTP transport of `k2proto.js` when loaded from the device, WebHID otherwise. Routing and JSON are pure code in `k2/net/http_api.hpp` (`tests/test_http_api.cpp`). RAM is static: 3 connections (request line plus a flag each), a 2 KB JSON buffer, lwIP pools (MEM_SIZE 6144), all in the `.mode_net` overlay member (present in every mode of a K2_NET=1 build, absent from the default build).
- Packet memory (512 B), per mode, checked by `static_assert` in `k2/drivers/usb_pma.hpp` and by `tests/test_usb_pma.cpp` (walks the served descriptor): HID 320 B (64 BTABLE + 128 EP0 + 128 EP1); HID+Net 464 B (EP1 128 + notification 16 + 2 x 64); with the debug shell (below) HID+Shell 360 B (+40 B).
- **WebUSB (`K2_WEBUSB=1`, on by default since 2026-11-19; hardware validation still open, see ROADMAP).** A vendor-class interface (class 0xFF, one bulk IN + one bulk OUT, 64 B, TinyUSB vendor FIFO mode with RX 128 / TX 512 B) carries the full remote protocol: the same 64-byte frames as the HID reports (request A5 4B, response A6 4B) but with no report-ID byte, so a browser or libusb host can talk to the K2 with no HID stack (Android Chrome has WebUSB and no WebHID). The device descriptor goes to bcdUSB 0x0210 and a BOS descriptor carries the WebUSB platform capability (landing page URL, served over the vendor control request) and the Microsoft OS 2.0 descriptor set (compatible ID WINUSB, device interface GUID), so Windows binds WinUSB with no INF. The remote dispatcher answers on the pipe the request came from (`Route{Hid,Vendor}`, set per request, sticky). The bulk pipe has no ZLP-free framing: a transfer that is a multiple of 64 B is followed by a zero-length packet, so hosts skip empty reads and reassemble 64-byte frames from the byte stream (`FrameAssembler`, `tests/test_frame_rx.cpp`). Log text lines stay on HID (and the CDC shell); a WebUSB-only mode has no live text log, use `log on` in the shell or `k2_remote.py log`. DFU_ENTER over the vendor pipe replies, then the usual detach/reset (whether the reply flushes before the detach is a hardware check). The landing page is the dashboard on the project's GitHub Pages site (`https://yarost12.github.io/open-k2-firmware/k2.html`, URL descriptor scheme byte 1 plus `yarost12.github.io/open-k2-firmware/k2.html`; `make site` stages `tools/web/k2.html` as `k2.html` at the site root, linked to and from the flasher page, relative references only), and the OS 2.0 DeviceInterfaceGUIDs value is a random version-4 GUID generated once for the project (`kLandingUrl` / `kInterfaceGuid` in `usb_webusb.hpp`, pinned by `tests/test_usb_webusb.cpp`).
- **USB link modes with WebUSB.** The stored record (`K2US`) gains a WebUSB flag (hid 1, net 4, webusb 8; flag 2 was the drive, retired in 1.4: `usbcfg::decode` turns a record that has it into HID, or WebUSB when that flag is set, and `usbcfg::init` rewrites it). Rules in `usbcfg::normalize()`: WebUSB turns Net off. Packet memory (512 B): WebUSB 320 B (64 + 128 EP0 + 128 vendor); WebUSB+Shell 360 B; HID+WebUSB+Shell 488 B (fallback, for comparing the two channels). All checked by `static_assert` in `usb_pma.hpp` and `tests/test_usb_pma.cpp`. Cost: about +2.2 KB text and +0.8 KB bss on the `K2_WEBUSB=1` image; the default image grows by about 150 B text and 16 B bss (the stored-record flag and the route plumbing). The default build has it on, so `make gate` covers it.
- **WebUSB on the host.** `tools/k2_usb.py` (pyusb/libusb) exposes the vendor interface as the same transport object as the hidraw one; `k2_remote.open_transport()` picks it when the K2 offers it and falls back to HID (`K2_TRANSPORT=hid|usb|auto` forces a choice; a `usb:<bus>:<addr>` path means vendor). Every tool that talked to the app goes through it, including the `k2_flasher --auto-dfu` DFU_ENTER. The bootloader stays HID (WebHID/hidraw flasher). Linux needs a udev rule for the USB node: `SUBSYSTEM=="usb", ATTR{idVendor}=="0716", ATTR{idProduct}=="5060", TAG+="uaccess"`. A claimed vendor interface is exclusive (hidraw is not), so two tools cannot hold the pipe at once; `ct_start` keeping its transport open after releasing the device lock therefore blocks the others. In the browser, `k2proto.js` has `webusbTransport`; the dashboard uses WebUSB when WebHID is missing and has a "Connect via WebUSB" button beside the WebHID one.
- The USB ISRs only feed TinyUSB's event queue; callbacks run from `usb::poll()`, so the log queue is single-context and lock-free.
- `usb::log` / `usb::log_fmt` copy one line (max 63 bytes) into a 16-slot queue of 64-byte reports and call `flush()`. A full queue drops the oldest line (`[USB] drop=`).
- Fixed-format lines use `K2LOG("[TAG] fmt\n", args...)` (`include/k2/core/log.hpp`): the format stays out of flash, the device sends `msg#<id> args` (%d decimal, %u/%x/%c hex, %s %XX-escaped). The build (`tools/logdb.py gen`) gives each format a stable ID in the append-only `tools/logdb.json`; commit it with the source. `k2_flasher.py monitor` and `proto_lab.py` decode on the fly; for a saved log or a CDC shell `log on` terminal use `python3 tools/logdb.py decode FILE` (or pipe stdin). Unknown IDs stay `msg#<id> args`. Runtime text (`[FAULT]`, `[DFU]` say(), computed strings) still goes through `usb::log`.
- **Debug shell (CDC-ACM).** The HID and WebUSB modes also carry a serial port (never Net; derived by `usbcfg::with_shell`, no setting of its own). Endpoints: notification EP4 IN 8 B, data EP5 OUT/IN 16 B bulk; RAM about 450 B (TinyUSB CDC FIFOs). Connect: `picocom /dev/ttyACM0` (DTR must be asserted; the left port needs a C-to-A cable). The line parser is `k2/core/shell.hpp` (pure, `tests/test_shell.cpp`); `src/core/shell_hw.cpp` maps commands onto `Remote::fc_cmd`, `Remote::pd_hard_reset`, `fusb302` and `dpdm`. Commands: `help`, `state`, `log on|off`, `dp|dm hiz|0|0.6|3.3`, `cc open <ms>`, `pd silent <s>`, `pd reset`, `pd rescan`, `fc trigger <proto> <mV> [confirm]`, `fc reset`, `stop` (the remote STOP: test, FC, PD to 5 V, spoof; no confirm), `sniff stream|stop`, `trace stream [all]|stop` (Black Box records as binary frames, see "Black Box"). Safety as the remote: a target above 5000 mV and the raw 0.6/3.3 V levels need a trailing `confirm`; the engine enforces the monitor ceiling and the inline refusals. Closing the port, unplug or suspend resets a shell-started trigger, ends `pd silent` and returns raw D+/D- to HiZ plus a line reset (5 V, passive idle). `log on` streams each chip log line (dropped when the 256 B TX FIFO is full). The protocol lab (`k2/core/lab.hpp` grammar, `tools/proto_lab.py` client) adds the accp/qc/afc/fcp/scp/vooc/ufcs/vivo/dpdm/vbus/pd command family: see docs/dev/PROTOCOL_LAB.md. **Since 2026-12-04 the parser, its backend and the lab are built only with `K2_LAB=1`** (`K2_SELFTEST=1` builds the parser for `selftest` without the lab families and the raw dp/dm, cc open, pd silent/rescan, sniff words; `K2_SHELL_CMDS` in `shell_hw_detail.hpp`, about 24 KB): the shipping port carries the log tap and the debug stream and drops typed bytes. `tools/k2sh.py` (`!line` / `sh line`) runs the shipping words on the host (`tools/k2sh_words.py`) over remote ids with the same printed text, pinned by `tests/fixtures/shell_words.json` (written by `tests/test_shell_words.cpp` from the real parser and encoders and copies of the old printers); `log on|off` and `stream` / `trace` go over 0x2C CDC_STREAM, `state` reads PD_TRIGGER_STATUS's contract tail. Over HID, `fc trigger` above 5 V and `twin run` arm the dead-man lease; interactive k2sh keeps it alive, and on exit cancels a twin run it started and stops a lease it armed (what closing the old port did). The web Terminal never used the CDC shell (its commands are k2_remote's) and is unchanged. Lab lines still go to the port; a shipping build answers nothing and k2sh says it needs `K2_LAB=1`.
- Debug has no other channel: SWJ is disabled because PA13/PA14/PA15/PB3/PB4 are buttons and LCD lines. Add a `[TAG] ...` log line to make a hypothesis observable.

## Remote control and screenshots

The Connection page (`ui_connection_page.cpp`; pure row model `include/k2/ui/ui_connection.hpp`; tab and match
arithmetic `k2::pdtabs`) shows the Source, Cable and Sink tabs. It transmits only from an action
(Refresh, Read cable, Identify) and, once per attach, the auto read of the charger (`pd::AutoRead`, `core/survey.cpp`: the
survey's Wire and EPR steps over the contract the K2 holds; `Ui::auto_read_block()` and the inline latch stop it at once). The D+/D- scanner (`fc_scan`) is the SCAN entry of the
Trigger submenu: it calls `fctrig::scan_start(confirmed, false)` after the confirmation, probes
FCP/SCP/AFC/QC2/QC3/VOOC/QC3+, resets between protocols, and rechecks link, monitor, source presence and
voltage-ceiling guards throughout the scan, including reset waits. It never overrides the link guard or starts by
itself. Host tests: `tests/test_fc_scan.cpp` (scanner against a fake charger), `tests/test_ui_trigger.cpp`.
Remote FC results keep a four-byte record (protocol, outcome, VBUS); seven records occupy 38 of the 58
response-payload bytes. `FcInfo` has seven slots (wire capacity is twelve); Python/JS decode the transmitted count
and the dashboard iterates every decoded result. Detailed per-step failure reasons stay local to the UI and do not
extend the remote wire format.

The K2 can be driven from a PC over the same HID interface as the log (no new endpoint, descriptors unchanged). `tools/k2_remote.py` is the host client; `src/core/remote.cpp` the firmware side; `include/k2/core/remote_proto.hpp` / `src/core/remote_proto.cpp` the pure frame codec (host-tested with a fake backend in `tests/test_remote_proto.cpp`).

### Entering the bootloader (DFU)

The bootloader checks `K200` at 0x08004010 and the commit marker at 0x08004400 before jumping to
the app. `k2::dfu::enter()` clears the K200 word (0x08004010 and
0x08004012, pure bit-clear) through `k2::flash`:

- Allow-list: only those two half-words and only the value 0; everything else, including the
  bootloader region, returns `Status::Refused` before a register is touched (`static_assert`s pin the
  address above 0x08004000).
- Run from RAM: the app and the code that runs live in the same flash bank, and programming stalls
  fetches from that bank. The unlock/program/wait/lock sequence is one `.ramfunc` function (placed in
  `.data` by `link.ld`, copied by `Reset_Handler`) with PRIMASK set, calling nothing.
- Sequence: log `[DFU] entering bootloader`, flush USB logs, clear, read back, log `marker cleared,
  resetting`, 3 SRAM windows as `[RAM]` lines (all inside the 96 KB that is mapped by default), park the FUSB302 (software reset) and the LCD (display
  off, sleep in, backlight off), USB detach, `crm::deinit()`, then `sysreset::wipe_and_reset`: zero
  SRAM 0x20000000..0x20017FFF (96 KB) with a register-only loop (FAULTMASK + CCR.BFHFNMIGN), then SYSRESETREQ or an IWDG reset (PR /4, RLR 1, ~0.2 ms). A failed clear
  or readback logs and returns without a reset.
- Reset mode: `DFU_ENTER` takes an optional 5th payload byte (0 sys, default; 1 iwdg; else BadArg),
  `k2_remote.py dfu --confirm --reset sys|iwdg`, `k2_flasher.py flash --auto-dfu --dfu-reset sys|iwdg`.
  The app logs `[RST] CTRLSTS=... PIN POR SW ...` at boot (flags accumulate from power-on; never cleared).
- Triggers: remote `DFU_ENTER` (0x30, payload `DFU!` plus the optional mode byte; BadLength / BadArg
  otherwise; the response is sent first), `k2_remote.py dfu --confirm`, the WebHID button (with a confirm dialog),
  `k2_flasher.py flash --auto-dfu`. An on-device trigger is deliberately not built; if wanted, hold
  BACK+MINUS for 10 s on a dedicated screen.
- 96 KB limit: the AT32F403A maps 96 KB of SRAM unless EOPB0 selects 224 KB. A read above 0x20018000
  bus-faults; the first dump of ebf0db0 read 0x20037FC0 and hung the app (HardFault spin, USB attached).
  Nothing in dfu/sysreset touches SRAM above 96 KB. The EOPB0 value is not read at runtime.
- Fault handler (`k2::fault`, `fault.hpp`, `fault.cpp`, pure formatting in `k2/core/fault_calc.hpp`):
  `fault::init()` enables MemManage/BusFault/UsageFault. NMI/HardFault/MemManage/BusFault/UsageFault
  are naked entries that pick MSP/PSP and call `k2_fault_main`: logs `[FAULT] <HF|BF|MM|UF|NMI> PC= LR=
  CFSR= BFAR=` and `[FAULT] HFSR= MMFAR= SP= PSR=`, pumps USB by hand for ~80 ms (`usb::pump()`:
  interrupts are off), then `usb::detach()`, `crm::deinit()`, SYSRESETREQ. A fault inside the handler
  resets at once. The handler runs on the MSP stack (`.msp_stack`), not on the application's PSP stack, and
  switches the MPU off first, so a stack overflow trapped by the MPU guard is reported as `[FAULT] SO ...`
  (see "Stack layout").
- `DEBUG_FAULT` (0x31, payload `BOOM` + kind: 0 undefined instruction, 1 read of 0x20037FC0, 2 runaway recursion
  until the stack guard faults; else BadArg, BadLength if not 5 bytes), `k2_remote.py fault --confirm
  udf|read|stack`: the response is sent, then the fault.
- `FACTORY_WIPE` (0x33, payload `WIPE` [+ reset byte 0 sys / 1 iwdg]; BadLength unless 4 or 5 bytes, BadArg for a
  wrong magic or reset > 1; not offered over HTTP), `k2_remote.py factory-wipe --confirm`: erases everything this
  firmware owns and enters the bootloader (`k2/core/factory_wipe.hpp`, pure sequence over an Env seam, host-tested). Order: unmount littlefs,
  erase the 105 sectors of the volume and the debug ring (0x080CB000..0x080FF800) ascending through the guarded
  `flash::store_erase` (the native pages inside that range are left erased; `k2_flasher.py restore-native` puts them
  back); the kept top page is not in the list and the guard refuses it. Read every listed sector back as 0xFF, zero this firmware's backup registers DR22..DR37
  (`session::wipe()`; DR1..DR3 / DR11..DR18 and the boot trace's stay), then queue the same DFU entry as
  DFU_ENTER (`dfu_now()`), so the app never boots again and cannot re-format the volume. The reply (14 bytes: err,
  sectors, erased, verified, failed u16 each, first_fail u32, flash status) is sent before the DFU entry and only
  after the whole wipe (seconds; the host waits up to 30 s). err 1 = erase failed, 2 = verify failed: no backup
  clearing, no DFU, the K2 stays in the app (volume unmounted until the next boot formats it); the CLI exits 6.
- `FLASH_DUMP` (0x34, request addr u32 LE + len u8, response addr, len, data; len 1..48, window inside
  0x080E0000..0x08100000 else BadArg, BadLength unless 5 bytes; read only, offered over HTTP),
  `k2_remote.py flash-dump DIR`: reads 0x080E0000..0x08100000 through the app twice, compares
  both passes and writes `DIR/native_nvram.bin`. Meant for a unit on a build before the 0x080CB000 layout whose
  bootloader refuses reads above 0x080E3000; on this layout that area is the volume.
- Flasher states: `--auto-dfu` tells "app answering" (ping answered) from "hung" (the device enumerates
  as the app but ping times out): hung means replug in DFU, with a hint to check the log for `[FAULT]`.
- Deaf bootloader (reverse-engineered on hardware, 2026-11-14): the bootloader re-arms its OUT endpoint only
  after it answered a frame it understands. One frame it does not understand (an app `PING`) leaves every
  later write timing out ("HID write failed: Connection timed out") until a USB bus reset (2/2 on a bootloader
  that answered the flasher a moment before). It shares the app's VID:PID, so anything that opens "every K2" can
  do it: the dashboard (`tools/web/k2.html`) did, by auto-opening the bootloader on the WebHID connect event
  and pinging it ~0.6 s after it enumerated. Rules: host code tells the bootloader by its USB strings
  (product `WITRN.K2`, serial `20230727`) and sends it no app frames (`k2_remote.open_transport` raises
  `BootloaderDetected` before writing, `k2proto.hidRole` keeps the dashboard off it); `k2_flasher` resets the
  USB port (`USBDEVFS_RESET`, what `usbreset 0716:5060` does) before each retry of its first bootloader
  handshake, which brings a deaf bootloader back (the hidraw node survives the reset, so a browser tab sees no
  new device and does not write again). The WebHID flasher cannot reset the port: it tells the user to close
  the other page and replug.
- Recovery: hold MINUS while plugging in USB, then flash. Flashing rewrites the page, which restores
  the marker. If the bit-clear does not force DFU the app boots again; next candidate is the commit
  marker 0x08004400 (change `kDfuMarkerAddr`).

### Protocol

Every message is one 64-byte HID report on EP1 (OUT = request via SET_REPORT/EP1 OUT, IN = response).

| | Layout |
|---|---|
| Request | `A5 4B cmd seq len payload[<=59]` |
| Response | `A6 4B cmd seq status len payload[<=58]` |
| Screenshot stream frame | response-shaped, `cmd = 0x8A`, payload `strip, flags, RLE bytes[<=56]` |
| Change event (unsolicited) | `A8 4B kind seq 00 len payload`, kind 1 = change, payload `bits` (EVENTS 0x10, below) |

Commands: 1 PING, 2 BUTTON, 3 GET_STATE, 4 GET_PDOS (head or head + PDO record, then a 5 B tail: PDP W u8, its source u8 0 none / 1 extended caps / 2 derived from the PDOs, EPR PDP W u8, raw Source_Capabilities header u16; old firmware replies 4 / 19 B, new 9 / 24 B), 5 GET_EMARKER, 6 ACTION (`[id]` or `[id, confirm]`; the ids that can raise VBUS above 5 V or drive D+/D-, FcScan 4, answer NeedConfirm without the confirm byte, decided by `remote::action_needs_confirm`; id 8 LinkReset is the place pages' Reset & re-read, `Ui::link_reset`: without the confirm byte a live charger link answers NeedConfirm, else a 1-byte reply 0 rescanning, 1 Hard Reset, 3 self-powered refused, 4 busy, 5 no link), 7 SET_PAGE, 8 REBOOT, 9 LOG, 10 SCREENSHOT, 0x10 EVENTS (change events, `k2/core/change_events.hpp`: `[op]` 0 status, 1 arm and keepalive, 2 off -> `[on, seq, was_on, bits]`; while armed the K2 pushes one `A8` report per ~100 ms at most, carrying what changed since the last one: bit0 cards, bit1 run, bit2 pdspec, bit3 contract, bit4 settings, bit5 cables, bit6 twins, bit7 resync; seq counts the reports so a host sees a missed one; sent only on the arming request's route, only from the main loop's slot after `Remote::poll` (never inside a response or a screenshot / ripple stream), and only while a host keeps sending requests (30 s of silence or a USB reset ends it); refused over the HTTP bridge; `K2Remote.onChange`, `k2_remote.py events`), 0x20 DEBUG_PDOS, 0x30 DFU_ENTER (payload `44 46 55 21`), 0x31 DEBUG_FAULT (payload `BOOM` + kind), 0x32 FC (active fast-charge trigger), 0x33 FACTORY_WIPE (payload `WIPE`, see above), 0x35 BOOT_INFO (see "Boot info"), 0x37 POWER (idle levers: `k2_remote.py power`, layout in the 0x37 block of `remote_proto.hpp`; empty request reads), 0x38 SETTINGS (every K2 Settings row by id, `k2/ui/settings_wire.hpp`, written through `settings::write` in `src/ui/settings_set.cpp` with the Settings page's own setters and store; `[]` reads -> `[n, build, usb_now, value u16 LE x n]`; `[1, id, value u16 LE, flags]` writes one row and answers the read; BadArg for a value the row does not take, Busy while a test or tool owns the ports, NeedConfirm without flags bit0 for a USB Link mode that drops the request's own transport (HID or WebUSB); an open Settings or USB Link page re-reads on `settings::remote_epoch`; `k2_remote.py settings`, `K2Remote.settings/settingsSet`, `tests/test_settings_table.py` holds the three tables equal), 0x40 IDENTIFY_DEVICE, 0x41 PD_REQUEST, 0x42 PD_RESET, 0x43 PD_TRIGGER_STATUS, 0x44 PD_RELEASE, 0x48 PD_ATTACH (`[mv u16]`, `[mv, ma u16]` or `[mv, ma, flags]`, flags bit0 = confirm, the PD_REQUEST bit, nothing else; no target = 5000 mV; the verdict is `pd::attach_verdict`: a charger test or FC release owns the ports -> Busy + `pd::Err::Busy`, a sink behind the K2 (inline, a sink Rd or a foreign Request) -> BadArg + `pd::Err::Inline` with no Rd and nothing transmitted, a target above 5000 mV without the flag -> NeedConfirm; a refusal replies status + one err byte and no snapshot; the HTTP raw bridge needs `confirm=1` for it like PD_REQUEST; the first call with no source caps in hand presents Rd only and takes the source's own 5 V, a call with caps picks the PDO with `pd::pick_attach_pdo` (`k2/pd/attach_pick.hpp`, host test `tests/test_attach_pick.cpp`): the target clamped to the monitor ceiling, then, best first, a fixed PDO at exactly the target, a PPS / AVS range holding it (requested at the target), the lowest fixed PDO at most 1 V above it, above 5 V the highest fixed PDO below it, else PDO 1 (until 2026-11-11 every range outranked every fixed level, so a 5 V attach on the NOVOO RG100 took its PPS APDO); the confirm rule applies to the chosen level, not the target. An accepted attach HOLDS its contract (`SinkStatus.held`), 5 V included: held means the host owns this contract and a re-announced list is answered with the same level (`lookup_held`), not that a keep-alive runs (only PPS, AVS and EPR send one). The charger test's 5 V steps rely on that flag (plateau and renewal checks), so a held 5 V contract is by design and every reader of `held` must accept it: the lease settles on it (below), `Ui::busy_why` reports PdHold (a charger-test START refused "Holding PD. Release it") only for a `pd::user_hold` on a K2 that is neither self- nor bus-powered and outside a run's Rd or a re-read's own leftover, `pd release` of a Ready 5 V hold asks PDO 1 again. The driver's own PDO 1 answers to caps (`Sink::answer_5v`: the run-start Request, acked caps including the self-power hold, the re-request after a Hard Reset) set `held` too, because the sink answers a re-announce during Requesting / Transition only while held, and mark it `SinkStatus.auto_hold`; any trigger clears the mark. `pd::user_hold` (held and not auto) is what "somebody owns this contract" means: the PdHold busy reason, the `stop` report's pd bit and the charger test's release and unsafe-exit checks read it, and `pd::auto_own_hold` (an auto hold Ready at PDO 1 at vSafe5V) lets the Ra arming take it over like the self-hold. PD_TRIGGER_STATUS appends it as byte 20, `k2_remote pd status` prints `held=True(auto)`; until 2026-11-11 a twin run's re-attach left `held=True` that looked like a user's and stalled each charger-test release 8 s) (active PD), 0x4B STOP (no payload, BadLength otherwise; no confirm and never gated over HTTP, it only goes to 5 V and idle; one backend call, `k2::stop::stop_all` in `k2/core/stop.hpp`, in this order: cancel a charger test, stop any FC trigger with the measured 5 V release, release PD to 5 V (a no-op at 5 V), disarm a spoof; reply 6 bytes `[active before: bit0 test, bit1 fc, bit2 pd, bit3 spoof; vbus_mv i32 LE, -1 = monitor not ready; fc_release_busy]`; the `[RMT] stop ...` log line and the CDC shell `stop` use the same path), 0x4C LEASE (the host dead-man lease, pure timing in `k2/core/lease.hpp`, host test `tests/test_lease.cpp`; request `[0]` status or `[1, seconds u16 LE]` set the length (0 = the default 30 s, above 600 BadArg, any other shape BadLength); reply 6 bytes `[armed, left_s u16 LE (rounded up), length_s u16 LE, ended]` with ended 0 none, 1 expired, 2 host gone, 3 released, 4 settled, 5 test running; no confirm and never gated over HTTP. The dispatcher ARMS it when a host command that can leave the output above 5 V is accepted: `pd request` / `pd attach` above 5 V, `fc trigger` above 5 V, `fc scan` (both the FC op and ACTION FcScan); every other valid request from the host, any transport, REFRESHES a running lease (it arms nothing, so a shell command never arms: only `Remote::lease_arm` called by the dispatcher does). `Remote::poll` ticks it once per pass: silence for the lease length runs `Remote::stop` (`[RMT] lease expired: stop`), and the USB link dropping while armed runs it at once (`[RMT] host gone: stop`); arming logs `[RMT] lease armed <s>`. It ends WITHOUT a stop on the host's own `stop` / `pd release` / `pd reset` / `fc reset` (released), on a charger test starting (a test owns the ports itself and is never host-owned voltage, so a lease never cancels it, even when the cable is pulled meanwhile) and on a verified 5 V for an unbroken 5 s (settled), the pure `lease::safe_5v` (pinned in `tests/test_lease.cpp`): no FC trigger or scan, the monitor reading 4.5..5.5 V, no release verification running, and either an idle sink with no hold or a Ready contract at 5.5 V or below, held or not; a sink still negotiating (Requesting, Transition, EPR entry, Aborting) never counts, and an attach still waiting for the source capabilities raised nothing, so it never armed one. Until 2026-11-11 only an idle unheld sink counted, so a twin run or a `pd attach` 5000 that ended on a held PDO 1 contract left the lease armed until it expired into a needless stop (NOVOO RG100, `runs/2026-11-11-novoo-alone/`). A set-length applies to the NEXT arm only within 5 s of the set, so a refused command cannot leave a long lease behind for an unrelated arm. Client side: `k2_remote.py --lease N` sends a set just before the arming command, `--hold` pings until Ctrl-C and then stops, `lease [seconds]` and the `"lease"` key of an arming command's `--json` result read it; the web page polls it (its own GET_STATE poll is the keep-alive) and shows the time left in the header), 0x50 CABLE_R (retired in 1.4: reserved, answers UnknownCmd), 0x70 BLACKBOX (ring read / clear / freeze / status / captures, see "Black Box"), 0x62 CARDS (charger report cards, see "Charger report cards"), 0x61 EM_LIB (saved cables; first byte is the op: 0 list `[0,start]` -> `err,total,n,seq u16*n`; 1 get `[1,seq u16]` -> `err,seq,name[24],vid u16,pid u16`; 2 save the inline cable `[2]` -> `err,seq,existed`; 3 delete `[3,seq u16,1]` (the 1 is the confirm byte); 4 rename `[4,seq u16,name 1..24]`; 5 spoof `[5,0]` status / `[5,1,seq u16]` arm / `[5,2]` disarm -> `err,active,requests u16,replies u16,seq u16`; err 0 Ok, 1 Full, 2 Invalid, 3 NotFound, 4 Flash, 5 Exists, 6 Inline = a live sink is attached, arming refused), 0x60 STORE (`[op]` 0 list / 1 save-emarker = save into the library like EM_LIB 2 / 3 save-log; op 2 (erase) is retired and answers BadArg; response `err, count, flags, slot, log_len u16, bank, native records`; op 8 read-log `[8, off u16]` -> `off u16, total u16, n, data[n]` reads the saved log back in 48-byte chunks, read-only, never Busy); all ids are checked unique by a static_assert in remote_proto.hpp). Status: 0 Ok, 1 UnknownCmd, 2 BadLength, 3 BadArg, 4 Busy. Buttons are 0 Back, 1 Minus, 2 Ok, 3 Plus; rotation pages 0 Home, 1 Detail, 2 Charger test, 3 Lines, 4 Tools, 5 Settings; menu pages 6 + Menu (16 Connection, 17 Diag, 18 QR test, 19 Device twins, 20 Loop probe, 21 PD Stress, 22 PD diagnosis, 23 Battery; 15 Share is refused, it needs a record, and 9 (the retired Cable R slot) is refused); tab aliases 24 Connection/Source, 25 Cable, 26 Sink (`SET_PAGE` is BadArg for index >= 27 and closes any open submenu; `GET_STATE.page` reports 6 + Menu while a submenu is open). PDO type bytes equal `k2::pd::PdoType` (1 fixed, 2 battery, 3 variable, 4 PPS, 5 AVS); power chip bytes equal `k2::power::Chip`. `usb::on_remote_report()` (called from the TinyUSB SET_REPORT callback) only queues the frame; `Remote::poll()` runs from the main loop and returns an action (`Reboot`, `Screenshot`) for `main.cpp` to carry out. The text log is switched off by `LOG off` so a client owns the IN endpoint (`usb::log_enable`, `usb::send_report`, `usb::tx_free`).

BUTTON injects a press into the same `ButtonDetector` path as the physical keys (30..10000 ms; the client's `--long` holds 700 ms, the firmware long-press threshold is 500 ms; `press back --ms 5000` triggers the reboot hold), so remote and hardware input are indistinguishable to the UI.

### Charger-suite RAM retrieval

`CHARGER_TEST` (`0x0B`) is read-only, including while the runner is active, releasing or unsafe.
No operation byte or mutating variant exists. All integers are little endian:

| Request | Response payload |
|---|---|
| empty (metadata) | `schema u8=1, run_id u32, revision u32, state u8, reason u8, total u8, current u8, start u8=0, n u8=0` (15 bytes) |
| `start u8, run_id u32, revision u32` (9 bytes) | same 15-byte header, then up to two 16-byte rows |
| row | `group u8, pos u8, flags u8, target_mv u16, request_ma u16, measured_mv u16, verdict u8, reason u8, detail u8, raw_pdo u32` |

Enums match `k2/chargertest/charger_test.hpp`; flags bit 0 is continuous and bit 1 AVS, other bits zero.
Indices are zero-based (`pos` remains the driver's one-based PDO position); `current==total`
means the plan is exhausted. Measured voltage is the runner's stored result, not a new/live
sample; zero means unrecorded or a clamped non-positive/missing sample. PD request detail >=128 encodes `pd::Err + 128`; other PD
details encode `SinkResult`, legacy details `fc::Fail`. Raw detail is retained in JSON.
Wrong request lengths answer BadLength; `start>total` BadArg; stale run/revision Busy with no rows.
`start==total` is a valid empty end page. An empty plan returns metadata, not an error.

`Remote` borrows a const span from `Ui`/`ChargerTestPage`/`Runner`; encoding uses the existing
bounded dispatcher response buffer, not a duplicate result table. Two 32-bit scalars track the
boot-local run and exported-state revision. Timer-only polls do not change the revision;
stored result/state/index/reason changes do. Reads neither poll the runner nor touch drivers.
`k2_remote.py charger-test status` reads metadata; `results [--out PATH]` pages the table and
checks final metadata, rejecting changes rather than exporting mixed evidence. It has a bound
of 50 calls for all 95 rows, no automatic retry loop and no fallback to active commands.
`--json` prints the same evidence object; `--out` writes host JSON only after successful retrieval.
The JS command table is synchronized; the dashboard's Charger test page reads the same forms (and starts runs, below).

**The screens as data (`req [3]`, the view).** A one-byte request `03` (read-only like the rest) answers with what the
charger-test screens show, so a host does not need a screenshot: `stage u8, cursor u8, rows u8, flags u16, confirm_left_ms u16,
wait_elapsed_ms u16, wait_total_ms u16, run_elapsed_s u16, card_no u16, delta_n u8, delta_runs u16, runnable u8, skipped u8,
refusal u8, refusal_mv u16, pps_points u16, avs_points u16, topology u8, run_guard u8, rmdo u8`, then the footer's words
(0 to 27 characters, exactly what the footer paints). Flag bits are `kCtView*` in `remote_proto.hpp`. The session half is read
from RAM (`ChargerTestSession::view()`); the Review preview is refreshed there with the same `update_summary()` the page tick
uses, so it is live with no page on screen; `rows` and `message` come from the page (`ChargerTestPage::describe()`) and are 0 /
empty while it is not on screen (`on_screen` clear). The Waiting clock (`wait_total_ms`, from `wait_total_ms()`, also the
paint's bar) and `run_elapsed_s` read 0 outside Waiting / Running. Timers saturate at 65535. An older firmware answers
BadArg (BadLength for a longer request), which the host reports as "no charger-test view". A one-byte `req [10]` (the now) names what the Running header shows inside an interlude (identity probe, SVOOC ceiling), where `current` is the next unit's first row: `interlude u8, what u8, pos u8, mv u16`, then the name (0 to 13 characters, `step_label::interlude_label`); an older firmware answers BadArg and the host keeps the index. On a deep-sweep row in flight (interlude 0) `pos` is the Running view's "Sweep n%" (`ctsweep::range_pct`) and `mv` the setpoint whose Request is out; `what` stays 0 and `mv` 0 means no point (no sweep, no Request out yet, or a firmware before this): the hosts decode it as `now.sweep = {pct, set_mv}`. `k2_remote.py charger-test view`
(`--json` gives `stage, cursor, rows, on_screen, confirming, confirm_left_ms, confirm_reattach, wait{elapsed_ms, total_ms,
retry, paused}, run_elapsed_s, card_no, delta_n, delta_runs, preview{runnable, skipped, refusal, refusal_mv},
sweep_points{pps, avs}, guard{topology, run_guard}, resume{pending, auto, gate_ready, held, behind_cable, rd}, self_supplied,
armed_is_pick, cable_armed, rmdo, message`).

**START and CANCEL (`req [4, flags]`, `req [5]`).** The only two ops of 0x0B that change anything, and both are the device's own
keys: START is the OK pair on Review (the preview refusal, the 5 s confirm window, then the second press), CANCEL is BACK.
`flags` bit 0 is the confirm bit (`kCtStartConfirm`, required: NeedConfirm without it, like every command that raises VBUS; over
HTTP the bridge also wants `confirm=1`), bit 1 picks the "All tests" preset (`kCtStartAllTests`; clear = the draft selection
stays), bit 2 is retired (was the any-list flag; never reused, BadArg), other bits BadArg. When the charger's PDO list differs from its card's last run for the same cable lane (plain and 5 A cables together, each OEM spoof its own, an empty OEM lane falls back to the plain list), START holds at the Warning stage and the status stage reads `listwarn`; a second remote START (or OK on the device) confirms and goes on, and the tools print the warning text first (PD Spec's start flag bit 2 is retired the same way; its status flag bit 2, held at the warning, stays). `Ui::charger_test_start()` opens the Charger test page (leaving it cancels a run) and calls
`ChargerTestSession::remote_start()`, which goes to Review and opens the confirmation with the device's `open_confirmation()`;
`poll()` then confirms it through `confirmed_start()` once the Ra guard's window is full, so the guard, the cable identity, the
Waiting stage and the preflight all run exactly as for two key presses. Reply (4 bytes): `result` (0 accepted, 1 refused),
`reason` (`charger_test::Reason`, the preview's), `refusal_mv` u16. Busy while a run, a wait, a resume prompt or a remote
confirmation holds the test. Accepted means the window is open: the run then starts (the run id goes up), or the K2 refuses later
on its own screens (the guard's Refuse stage, or Review again after the wait with the reason in the metadata and the footer's
words). A key press or a changed offer drops a remote confirmation as it drops the device's (`[TEST] remote START dropped`).
CANCEL answers what it stopped (`kCtStop*` = `ChargerTestSession::Stopped`: nothing, run, wait, confirmation, refusal screen,
resume prompt) in BACK's order. START never arms the remote lease. Units and cable identity stay on CHARGER_UNITS 0x0C /
CHARGER_CABLE 0x0D, sent before START. Hosts: `k2_remote.py charger-test start [--units] [--cable] [--keep-selection]`
(follows the stages until the run id moves or a refusal, closing a Refuse stage with CANCEL) and `charger-test cancel`;
`K2Remote.chargerTestRun()` / `chargerTestCancel()` in `tools/web/k2proto.js` for the dashboard;
`tests/test_ct_remote_ids.py` keeps the ids, flags, unit tables and stop names equal in all three.

**What the host can read (shell parity).** One row per command that replaces a screenshot:

| Command | Reads | Not on the wire |
|---|---|---|
| `CHARGER_TEST` `req [3]` | the wizard stage, cursor, row count and footer words, the START confirmation clock, the Waiting and Running clocks, the Review preview and refusal, sweep point counts, resume and Ra-guard state | the row texts of the lists (their data is in the results / cable / units commands); pixels |
| `GET_STATE` `req [1]` (`k2_remote --json state`, merged into the state object) | session energy (mAh) and elapsed time (frozen at unplug), the Home protocol line (kind, limit mA, max mV, Type-C mA), the busy reason, 5 V release, topology, wait kind, why PD is absent, the open-CC level, the menu stack, the Connection tab / popup / details, the list cursor (`sel` / `count`), the Home trend window, and the hold / rotation / e-marker / identify flags | the row texts and values of the pages themselves; a list cursor on pages that do not bind the shared row list (`sel` is null there) |
| `GET_STATE` `req [2]` (`state.diag` in `--json state`) | the Diag page rows as numbers: FUSB302 device id, PD messages received, USB resets / interrupts, log reports sent / dropped, the longest main-loop gap since the last `[USB]` heartbeat line, USB configured. The other Diag rows are already in the base state (active CC, meter online and chip) and in `ping` (uptime) | the verdict marks and the footer message (derive them from these fields and `pm_online`) |
| `GET_STATE` `req [3]` (`state.keys` in `--json state`) | what the four buttons do on the page on screen: for `back` / `minus` / `ok` / `plus` the short- and long-press word (`short`, `long`, 7 characters at most, empty = nothing) and `dim`, plus `hidden` when the page covers the strip (the QR code) | the drawn text: a narrow slot drops the long word (the host can apply the slot widths), and the strip highlight of a held key |

### Screenshots

`SCREENSHOT` re-renders the page instead of reading the panel (the ST7789V is write-only on this board). `capture_screen()` (`src/ui/capture.cpp`) installs a `lcd::Sink` with `lcd::set_sink()`; `stream_begin/pixels/fill` then go to a `PixelSink` strip buffer instead of SPI3. The screen is cut into 60 strips of 4 rows; the UI re-renders the whole screen into the sink once per strip (`Ui::render_for_capture`), keeping only that strip's rows, and each strip is RLE565-encoded (`include/k2/ui/rle565.hpp`: token `0x00..0x7F` = run of 1..128 equal pixels, `0x80..0xFF` = 1..128 literals) and sent as stream frames, with `flags` bit 0 = last chunk of the strip and bit 7 = abort. Afterwards `Ui::resync()` redraws the real panel. Both HID and HTTP hold the same capture ownership flag for their entire transfer (including USB servicing and final resync), so an HTTP callback cannot steal the HID strip buffer. `k2_remote.py screenshot out.png --scale N` decodes and writes a PNG; `--debug` prints per-strip counts, `--dump-raw FILE` saves the raw frames. The RAM cost is the 1920 byte strip buffer (`bss`; it cannot live in the `.mode_*` overlay, because Net mode (K2_NET=1 builds) serves screenshots from that very region, and a stack buffer would eat 1.9 KB of the 8 KB stack budget). Settings > Screenshot (default on, `/prefs.cfg`) turns it off: the remote command answers `Busy`, the web route 503, and nothing renders.

### k2_remote.py

```
python3 tools/k2_remote.py ping | state | pdos | emarker | reboot
python3 tools/k2_remote.py dfu --confirm
python3 tools/k2_remote.py press {back,minus,ok,plus} [--long | --ms N]
python3 tools/k2_remote.py page {home,detail,chargertest,lines,tools,settings,connection,diag} # or 0..5; old names pd/source, emarker/cable, identify/sink open Connection on that tab
python3 tools/k2_remote.py action {pd-rescan,emarker,energy-reset,fc-scan,fc-reset,identify} [--confirm]   # fc-scan needs --confirm
python3 tools/k2_remote.py log [on|off]
python3 tools/k2_remote.py screenshot out.png [--scale N] [--debug] [--dump-raw FILE]
python3 tools/k2_remote.py debug pdos --fake N
python3 tools/k2_remote.py emarker list | save | delete <id> --confirm | rename <id> "<name>" | spoof <id>|off|status
python3 tools/k2_remote.py store list | save-emarker | save-log | read-log [--out FILE]
python3 tools/k2_remote.py watch [--interval MS] [--count N]
python3 tools/k2_remote.py bootinfo [--json]
```

`press` retries while the firmware answers Busy (the previous virtual press still runs) for the press time + 0.5 s, so presses chain in scripts. `action` waits up to 15 s (an e-marker scan blocks the main loop). On a timeout the client pings once: an answer means "did not finish in time", silence gives the DFU hint. The PING git field is 24 bytes.

The Python client is unit-tested against the same frame layouts (`tests/test_k2_remote.py`, run by `make test`).

### WebHID dashboard

`tools/web/k2.html` is a browser front end for the same remote protocol: one self-contained file (inline CSS and JS, no CDN, works offline), prototype status. It needs a Chromium browser (WebHID) and a secure context, which `http://localhost` is.

```
make web          # python3 -m http.server --bind 127.0.0.1 -d tools/web 8765, then open http://localhost:8765/k2.html
make web-sync     # after editing tools/web/k2proto.js: copy it into the <script id="k2proto"> block of k2.html
```

* Connect calls `navigator.hid.requestDevice` with a filter on 0716:5060; a device granted earlier reconnects on load and after re-enumeration. Reports are sent with `sendReport(0, frame)` (the descriptor has no report ID) and arrive through `inputreport`. A bootloader frame (`FF 55`) shows a DFU banner.
* `tools/web/k2proto.js` is the protocol layer (no DOM): `packRequest`, `parseResponse`, `classify` (response / bootloader / log / idle, the same split as `k2_flasher.is_log_report`), the decoders, `rle565Decode`, `Link` (seq 1..255, one request in flight, timeout, Busy retry, log and bootloader callbacks) and `K2Remote` (ping, state, pdos, emarker, adcRaw, ripple, identity, fc, probe, button, action, setPage, debugPdos, log, dfuEnter, screenshot). It mirrors `tools/k2_remote.py`; Python stays the reference. The same file is embedded in `k2.html`, and `tests/test_k2proto.mjs` fails if the two differ.
* UI: a 12-column card grid (folds to 6 and 1 columns, light and dark, numbers and hex in monospace). There is no virtual K2 and no screenshot on the page (`K2Remote.screenshot` stays for the tools). Cards:
  * Power: V, A (magnitude), W, flow arrow, mWh, a client-side timer (since connect, energy reset, or an energy counter that went down), Reset energy, the V/A/W chart (1..60 min).
  * USB-PD: spec revision, active CC, PDOs received (the PDO count; no PD message counter exists), the PDO table, link line (inline / waiting / stale, age) when GET_STATE is the 49-byte form, Refresh, Rescan, and a collapsed Debug block with the fake-PDO loader. A rescan on an inline link answers NeedConfirm (5): the page shows the refusal and a Rescan anyway button that resends with confirm.
  * Saved cables: list, save the current cable, rename (text field), spoof, delete (asks to confirm), Spoof off; refreshed on demand.
  * Cable / e-marker: all decoded fields, the part 2 detail when the firmware has it, Scan cable, "scanned X ago" (link age, else the local clock).
  * Lines / analog: D+, D-, CC1, CC2, aux in V, board NTC and MCU temperature in deg C, VREFINT raw and VDD (`4095 * 1200 / vref_raw`), the fast-charge verdict, and a collapsed ADC raw table (ADC_RAW, channels 0..7, 16, 17 and the scan slots).
  * Ripple: sample-time select (codes 0..7 = 1.5 .. 239.5 cycles), Capture (RIPPLE, 512 samples from 0x8B frames), canvas plot with min/max lines, statistics.
  * Device: firmware, git, protocol, uptime, chip, the firmware log switch, Reboot, Enter DFU (confirm dialog). There is no device-statistics command: USB resets / interrupts / TX / dropped / poll gap come from the `[USB]` log line, the reset cause from the boot-time `[RST]` line and the last `[FAULT]` line, all parsed by `parseLogStats`, so they need the log on. DEBUG_FAULT is not exposed.
  * Identity (GET_IDENTITY), Fast-charge trigger (FC) and PD trigger (PD_REQUEST/PD_RESET/PD_RELEASE/PD_TRIGGER_STATUS/PD_ATTACH 0x41-0x48, anything above 5 V asks a browser confirm and the firmware answers NeedConfirm without the flag; Attach defaults to 5 V and is refused inline): hidden until a probe on connect gets an answer other than "unknown command" (`K2Remote.probe`, the `PROBES` list in the page script). The Fast-charge card follows the on-device trigger page (`include/k2/ui/ui_trigger.hpp`): protocol select, Voltage -/+ stepping `FC_LEVELS[proto].mv` (default level per protocol), Engage (a second confirm above 5 V; `trigger` carries the confirm flag), Stop (`reset`), Scan (confirm). A BadArg refusal is explained by an FC status call (`fail` text); only "load attached" offers "Engage anyway", which resends with confirm plus allow-inline (flag bit 1) after another confirm, like the device's override arm. Firmware follow-up: a device-stats command (USB resets, interrupts, TX, drops, reset cause, last fault) would replace the log-line parsing.
  * Log console: follow switch, clear.
* Polling: GET_STATE every poll interval (default 500 ms); PDOs on a change of the state key and every 5 s, e-marker every 10 s or when the cable age shows a new scan, ADC raw and ping every 3 and 5 s, identity and fast-charge status every 5 and 3 s when present. The Link keeps one request in flight, so ripple and scans queue behind them.
* Linux: the hidraw node needs permission. The udev rule `/etc/udev/rules.d/99-witrn*.rules` has `SUBSYSTEM=="hidraw", ATTRS{idVendor}=="0716", MODE="0666"`; reload with `sudo udevadm control --reload && sudo udevadm trigger` and replug. Only one program can use the device: close `k2_remote.py` and `k2_flasher.py --monitor` first.
* Reports: `tools/web/k2report.js` is the one renderer of the dashboard and the results page /r/ (PD Spec, card, offers, compare, history, charts); `tools/web/k2report.css` its styles. `tools/web/k2history.js` keeps the browser history (IndexedDB `k2-history`, entries keyed by kind + FNV of the text, indexed by charger fingerprint; memory fallback). `tools/web/k2dash.js` holds the dashboard's report views and the extra wire reads (card payload, tag, Deep block, 0x71 status / list / stream, raw PD Spec blob; a method a test fake defines first wins). `tools/web/cardsteps.js` and `tools/web/transcap.js` are the JS twins of `report_card.decode_steps` and `tools/transcap.py`. `make web-sync` embeds all of them and the /r/ decoders (`docs/site/r/*.js`) into k2.html; `make site` stages the shared files beside /r/.
* `node --test tests/test_k2proto.mjs` runs the protocol tests (byte vectors shared with `tests/test_k2_remote.py`); `make test` runs them when `node` exists and prints a skip line otherwise.
