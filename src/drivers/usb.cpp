// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// USB glue, see k2/drivers/usb.hpp.
#include "k2/core/build_config.h"
#include "k2/core/hot.h"
#include "k2/core/tx_queue.hpp"
#include "k2/core/log.hpp"
#include "k2/drivers/usb.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <span>

#include "k2/core/fmt.hpp"
#include "k2/core/binlog.hpp"
#include "k2/core/logfmt.hpp"
#include "k2/core/logring.hpp"
#include "k2/drivers/pins.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"
#include "tusb.h"
#include "k2/core/build_config.h"
#if K2_NET
#include "k2/net/net.hpp"
#endif
#include "k2/drivers/usbcfg.hpp"
#if K2_WEBUSB
#include "k2/core/frame_rx.hpp"
#endif

namespace k2::usb {

Stats stats;

namespace {

constexpr std::size_t kQueueSize = 16;
constexpr std::size_t kSlotSize = 64;  // one HID report

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    volatile bool started{};
    bool cdc_hold = false;    // a screenshot owns the CDC bulk pipe (set_cdc_hold)
    bool hid_quiet = false;   // a trace push session owns the IN endpoint (set_hid_quiet)
    bool vendor_was_mounted = false;
    bool vendor_pending = false;        // frames written to the TX FIFO and not yet handed to the endpoint
    bool log_off{};                     // log_enable(false); stored inverted so zero = on
    bool hid_off{};                     // the build's mode has no HID function (init() copies !usbcfg::current.hid)
    Route route = Route::Hid; // where remote frames go (set_reply_route)
    Tap bus_tap = nullptr;
    TxQueue<kQueueSize, kSlotSize> queue{};
#if K2_WEBUSB
    remote::FrameAssembler assembler{};   // bulk OUT byte stream -> 64-byte request frames
#endif
    LogRing<2048> ring{};            // the big buffers last: every member starts inside one ldr/str offset (4 KB)
    BinLog<kLogBinBytes> bin{};
};
constinit ModuleState g_st;
#if K2_SCREENSHOT
#endif
#if K2_WEBUSB
#endif

}  // namespace

void set_reply_route(Route r) { g_st.route = r; }
Route reply_route() { return g_st.route; }

void flush() {
    while (const std::uint8_t *r = g_st.queue.front()) {
        if (!tud_hid_ready() || !tud_hid_report(0, r, kSlotSize)) break;
        g_st.queue.pop();
        stats.log_sent++;
    }
#if K2_WEBUSB
    if (g_st.vendor_pending) {
        tud_vendor_write_flush();
        g_st.vendor_pending = false;
    }
#endif
}

void hold_detached() {
    reg::crm().APB2EN |= reg::Crm::APB2EN_GPIOA;
    pins::usb_dm.clear();   // latch low first: the pins never drive high on the way to push-pull
    pins::usb_dp.clear();
    pins::usb_dm.mode(reg::Mode::OutPp50);
    pins::usb_dp.mode(reg::Mode::OutPp50);
}

void park() {
    using namespace reg;
    if (g_st.started) return;
    Crm& c = crm();

    // 1. NVIC: no USB interrupt may fire into a stack that was never started (USB_HP / USB_LP_CAN1_RX0).
    nvic().ICER[0] = (1u << 19) | (1u << 20);
    nvic().ICPR[0] = (1u << 19) | (1u << 20);

    // 2. Core: with its clock on, pulse the peripheral reset (whatever the bootloader left running), then write the
    //    pull-up off bit and power the PHY down while the clock still lets the writes land; only then gate the clock.
    c.APB1EN |= Crm::APB1EN_USB;
    c.APB1RST |= Crm::APB1RST_USB;
    c.APB1RST &= ~Crm::APB1RST_USB;
    usb_cfg() |= kUsbCfgPullupOff;
    usb_cntr() = kUsbCntrFres | kUsbCntrPdwn;
    usb_istr() = 0;
    const std::uint32_t cfg = usb_cfg();
    c.APB1EN &= ~Crm::APB1EN_USB;

    // 3. Pins: D+ and D- stay driven low (SE0), as hold_detached() has had them since boot entry. The line reads high when
    //    left undriven (a pull-up outside the MCU, hardware 2026-11-12), and a host that sees D+ high attaches to a device
    //    with nothing behind it: its descriptor reads fail and it power-cycles the port in a loop. SE0 is what an empty port looks like.
    pins::usb_dm.clear();
    pins::usb_dp.clear();
    pins::usb_dm.mode(Mode::OutPp50);
    pins::usb_dp.mode(Mode::OutPp50);
    K2LOG("[USB] off: core down, no pull-up, bus held SE0 cfg=%x\n", unsigned(cfg));
}

// SE0 before the pull-up appears: long enough for any host to register a clean disconnect, so the
// first attach after a setting change (reset with the cable plugged) starts from a fresh port.
constexpr std::uint32_t kDetachHoldMs = 150;

void init() {
    using namespace reg;
    Crm& c = crm();

    // 1. GPIOA clock; keep the USB core and ACC off while PA11/PA12 are reconfigured.
    c.APB2EN |= Crm::APB2EN_GPIOA;
    c.APB1EN &= ~Crm::APB1EN_USB;
    c.APB2EN &= ~Crm::APB2EN_ACC;

    // 2. Force a detach: D- and D+ driven low as push-pull so the host sees the device go.
    pins::usb_dm.mode(Mode::OutPp50);
    pins::usb_dp.mode(Mode::OutPp50);
    pins::usb_dm.clear();
    pins::usb_dp.clear();
    systick::delay_ms(kDetachHoldMs);

    // 3. D+ internal pull-up (PA12 input, ODR high) announces the device;
    //    D- floats. Mode first, ODR second: keeps D+ off the push-pull high.
    pins::usb_dm.mode(Mode::InFloating);
    pins::usb_dp.mode(Mode::InPull);
    pins::usb_dp.set();

    // 4. ACC trims HICK to 48 MHz from the USB SOF: limits 7990 / 8000 / 8010 around the
    //    8000 counts expected per 1 ms frame.
    c.APB2EN |= Crm::APB2EN_ACC;
    acc().C1 = 7990;
    acc().C2 = 8000;
    acc().C3 = 8010;
    acc().CTRL1 = Acc::CTRL1_CALON | Acc::CTRL1_ENTRIM | Acc::CTRL1_CALRSEL_HICK | Acc::CTRL1_SOFSEL;  // 0x33

    // 5. Route the 48 MHz HICK to the USB core and select PLL/5 = 48 MHz (CFG bit 27 and bit 23,
    //    USBDIV; bit 22 clear). MISC1 bit 25 and MISC2 bit 8 are the Artery HICK-to-USB gates.
    c.MISC1 |= 1u << 25;
    c.MISC2 |= 1u << 8;
    c.CFG = (c.CFG & ~0x08C00000u) | 0x08800000u;

    // 6. USB peripheral clock on APB1.
    c.APB1EN |= Crm::APB1EN_USB;

    // 7. TinyUSB: core reset, BTABLE, interrupts, pull-up connect, NVIC.
    const tusb_rhport_init_t rh_init{.role = TUSB_ROLE_DEVICE, .speed = TUSB_SPEED_FULL};
    tusb_init(0, &rh_init);
#if K2_NET
    if (usbcfg::current.net) {
        set_net_mac();
        net::init();
    }
#endif
    g_st.hid_off = !usbcfg::current.hid;
    g_st.route = !g_st.hid_off ? Route::Hid : Route::Vendor;
    g_st.started = true;
}

namespace {
bool detach_pins() {
    using namespace reg;
    if (!g_st.started) return false;
    g_st.started = false;                 // service() from the delay below must not touch the core
    tud_disconnect();                  // pull-up off where the core drives it
    nvic().ICER[0] = (1u << 19) | (1u << 20);   // USB_HP / USB_LP_CAN1_RX0
    crm().APB1EN &= ~Crm::APB1EN_USB;
    pins::usb_dm.mode(Mode::OutPp50);  // D+/D- low: the host sees SE0, i.e. a detach
    pins::usb_dp.mode(Mode::OutPp50);
    pins::usb_dm.clear();
    pins::usb_dp.clear();
    return true;
}
}  // namespace

void detach(std::uint32_t hold_ms) {
    if (detach_pins()) systick::delay_ms(hold_ms);
}
void detach_quiet(std::uint32_t hold_ms) {
    if (detach_pins())
        for (std::uint32_t i = 0; i < hold_ms; i++) systick::delay_us(1000);
}

bool configured() { return tud_mounted(); }
bool host_active() { return g_st.started && tud_mounted() && !tud_suspended(); }

Lines lines() {
    Lines l;
    l.core = g_st.started;
    if (g_st.started) {
        const std::uint16_t fnr = reg::usb_fnr();
        l.configured = tud_mounted();
        l.rx_dp = (fnr & reg::kUsbFnrRxdp) != 0;
        l.rx_dm = (fnr & reg::kUsbFnrRxdm) != 0;
        l.frame = fnr & reg::kUsbFnrFrame;
    }
    l.pin_dp = pins::usb_dp.read();
    l.pin_dm = pins::usb_dm.read();
    return l;
}

namespace {
// What dp_pullup() found before its first change: the core's pull-up bit, or PA12's mode nibble and output latch.
struct PullSaved {
    Pull kind = Pull::None;
    std::uint32_t cfg = 0;
    std::uint32_t mode = 0;
    bool odr = false;
};
PullSaved g_pull;

std::uint32_t pa12_mode() { return (reg::gpio(pins::usb_dp.port).CRH >> ((pins::usb_dp.n & 7u) * 4u)) & 0xFu; }
}  // namespace

Pull dp_pullup(bool on) {
    if (g_pull.kind == Pull::None) {
        g_pull.kind = g_st.started ? Pull::Core : Pull::Gpio;
        g_pull.cfg = reg::usb_cfg() & reg::kUsbCfgPullupOff;
        g_pull.mode = pa12_mode();
        g_pull.odr = (reg::gpio(pins::usb_dp.port).ODR & pins::usb_dp.mask()) != 0;
    }
    // init() leaves PA12 an input with its weak pull-up next to the core's 1.5k: "off" releases both, "on" with the core
    // brings back the pin as found, without it the weak pull-up is the only one there is.
    if (g_pull.kind == Pull::Core) {
        if (on) {
            reg::usb_cfg() &= ~reg::kUsbCfgPullupOff;
            pins::usb_dp.write(g_pull.odr);
            pins::usb_dp.mode(reg::Mode(g_pull.mode));
        } else {
            reg::usb_cfg() |= reg::kUsbCfgPullupOff;
            pins::usb_dp.mode(reg::Mode::InFloating);
        }
    } else if (on) {
        pins::usb_dp.pull_up();
    } else {
        pins::usb_dp.mode(reg::Mode::InFloating);
    }
    return g_pull.kind;
}

void dp_pullup_restore() {
    if (g_pull.kind == Pull::None) return;
    if (g_pull.kind == Pull::Core) reg::usb_cfg() = (reg::usb_cfg() & ~reg::kUsbCfgPullupOff) | g_pull.cfg;
    pins::usb_dp.write(g_pull.odr);
    pins::usb_dp.mode(reg::Mode(g_pull.mode));
    g_pull = {};
}

#if K2_WEBUSB
namespace {
// Move bytes from the vendor RX FIFO into the frame assembler, as many as the remote request queue can take: when the
// main loop is busy the FIFO fills, the endpoint NAKs and the host waits, instead of requests being dropped. The byte
// budget is whole frames minus what the assembler already holds, so a read never completes more frames than there are
// free slots.
void vendor_rx(std::uint32_t now) {
    if (!tud_vendor_mounted()) {
        if (g_st.vendor_was_mounted) {
            g_st.vendor_was_mounted = false;
            g_st.assembler.reset();
            g_st.vendor_pending = false;
        }
        return;
    }
    g_st.vendor_was_mounted = true;
    while (tud_vendor_available() != 0) {
        const std::size_t room = remote_free();
        if (room == 0) {
            g_st.assembler.hold(now);     // our backpressure, not a stalled host: the partial frame keeps its clock
            return;
        }
        std::uint8_t chunk[kSlotSize];
        const std::size_t budget = room * kSlotSize - g_st.assembler.pending();
        const std::size_t want = std::min<std::size_t>({sizeof chunk, budget, tud_vendor_available()});
        const std::size_t n = tud_vendor_read(chunk, static_cast<std::uint32_t>(want));
        if (n == 0) return;
        g_st.assembler.feed(std::span<const std::uint8_t>(chunk, n), now, [](std::span<const std::uint8_t, remote::kFrameSize> f) {
            on_remote_report(f.data(), static_cast<std::uint16_t>(f.size()), Route::Vendor);
        });
    }
}
}  // namespace
#endif

void poll() {
    if (!g_st.started) return;            // USB link off (k2/drivers/usbcfg.hpp): the core was never started
    static std::uint32_t last_ms;
    static bool first = true;
    const std::uint32_t now = systick::millis();
    if (!first && now - last_ms > stats.poll_gap_max) stats.poll_gap_max = now - last_ms;
    first = false;
    last_ms = now;

    tud_task();
#if K2_WEBUSB
    vendor_rx(now);
#endif
#if K2_NET
    if (usbcfg::current.net) net::poll();
#endif
    flush();
}

void pump() {
    if (!g_st.started) return;
    tud_int_handler(0);
    poll();
}

void service() {
    static bool busy;
    if (!g_st.started || busy) return;
    busy = true;
    poll();
    busy = false;
}

// Copy one 64-byte report into the queue. Log lines never evict queued frames (tx_queue.hpp).
static void push(std::span<const std::uint8_t, kSlotSize> report, bool is_log) {
    if (is_log) g_st.queue.push_log(report);
    else g_st.queue.push_report(report);
    stats.log_dropped = g_st.queue.dropped();
    flush();
}

static void (*g_tap)(std::string_view);
void set_log_tap(void (*fn)(std::string_view)) { g_tap = fn; }

const BinLog<kLogBinBytes>& log_bin_ring() { return g_st.bin; }
std::size_t log_text(std::span<char> out) { return g_st.ring.snapshot(out); }
std::size_t log_bin(std::span<std::uint8_t> out, std::uint32_t& base_ms, bool& older) {
    const BinLogSnapshot s = g_st.bin.snapshot(out);
    base_ms = s.base_ms;
    older = s.older;
    return s.len;
}
std::array<std::string_view, 2> log_view() { return g_st.ring.view(); }

void log(std::string_view msg) {
    g_st.ring.push(msg.substr(0, kSlotSize - 1));   // what the HID line would carry
    if (g_tap) g_tap(msg.substr(0, kSlotSize - 1));
    // Log text is HID-only: no HID function (WebUSB modes) or the remote talking over the vendor pipe means no queue.
    if (g_st.log_off || g_st.hid_quiet || g_st.hid_off || g_st.route == Route::Vendor) return;
    std::array<std::uint8_t, kSlotSize> slot{};
    std::copy_n(msg.begin(), std::min(msg.size(), kSlotSize - 1), slot.begin());
    push(slot, true);
}

void send_report(const std::uint8_t* report) {
#if K2_WEBUSB
    if (g_st.route == Route::Vendor) {
        // Straight into the TX FIFO: it holds whole frames, so a frame either fits or is dropped (streamers wait on tx_free()).
        if (tud_vendor_write_available() >= kSlotSize && tud_vendor_write(report, kSlotSize) == kSlotSize) {
            g_st.vendor_pending = true;
            stats.log_sent++;
            flush();
        }
        return;
    }
#endif
    push(std::span<const std::uint8_t, kSlotSize>(report, kSlotSize), false);
}

std::uint8_t tx_free() {
#if K2_WEBUSB
    if (g_st.route == Route::Vendor) return static_cast<std::uint8_t>(std::min<std::uint32_t>(tud_vendor_write_available() / kSlotSize, 255));
#endif
    return g_st.queue.free();
}

bool cdc_ready() { return g_st.started && tud_mounted() && !tud_suspended() && tud_cdc_connected(); }
std::uint32_t cdc_free() { return tud_cdc_write_available(); }
std::uint32_t cdc_write(const std::uint8_t* data, std::uint32_t len) { return tud_cdc_write(data, len); }
void cdc_flush() { tud_cdc_write_flush(); }
#if K2_SCREENSHOT
void set_cdc_hold(bool on) { g_st.cdc_hold = on; }
bool cdc_hold() { return g_st.cdc_hold; }
#else
void set_cdc_hold(bool) {}
bool cdc_hold() { return false; }
#endif

void log_enable(bool on) { g_st.log_off = !on; }
bool log_enabled() { return !g_st.log_off; }
void set_hid_quiet(bool on) { g_st.hid_quiet = on; }
bool hid_quiet() { return g_st.hid_quiet; }

void vlog_fmt(const char* fmt, std::va_list ap) {
    char buf[kSlotSize];
    log({buf, fmt::vformat(buf, fmt, ap)});
}

void log_fmt(const char* fmt, ...) {
    std::va_list ap;
    va_start(ap, fmt);
    vlog_fmt(fmt, ap);
    va_end(ap);
}

namespace {
void vlog_packed(std::uint16_t id, std::uint32_t sig, std::va_list ap) {
    char buf[kSlotSize];
    std::va_list bin;
    va_copy(bin, ap);
    g_st.bin.push(systick::millis(), id, sig, bin);
    va_end(bin);
    const std::size_t n = logfmt::vencode(buf, id, sig, ap);
    log({buf, n});
}
}  // namespace

void log_packed(std::uint16_t id, std::uint32_t sig, ...) {
    std::va_list ap;
    va_start(ap, sig);
    vlog_packed(id, sig, ap);
    va_end(ap);
}

void log_packed16(std::uint32_t idsig, ...) {
    std::va_list ap;
    va_start(ap, idsig);
    vlog_packed(static_cast<std::uint16_t>(idsig & ((1u << kFoldIdBits) - 1u)), idsig >> kFoldIdBits, ap);
    va_end(ap);
}

void log_packed16_hi(std::uint32_t idsig, ...) {
    std::va_list ap;
    va_start(ap, idsig);
    vlog_packed(static_cast<std::uint16_t>((idsig & ((1u << kFoldIdBits) - 1u)) | 1u << kFoldIdBits), idsig >> kFoldIdBits, ap);
    va_end(ap);
}

StatsSnapshot stats_snapshot() {
    return {stats.resets, stats.isrs, stats.log_sent, stats.log_dropped, stats.poll_gap_max};
}

void log_stats() {
    K2LOG("[USB] gap=%dms isr=%d rst=%d sent=%d drop=%d\n", int(stats.poll_gap_max), int(stats.isrs),
            int(stats.resets), int(stats.log_sent), int(stats.log_dropped));
    stats.poll_gap_max = 0;
}

#if K2_HOST_REPORT
namespace {
}  // namespace
void set_tap(Tap t) { g_st.bus_tap = t; }

// The enumeration tap, before TinyUSB clears anything: the bus events in ISTR, and a SETUP on EP0 read straight from the
// packet memory (EP0's receive address in BTABLE). Only the first pending transfer is looked at (EP0 SETUPs come alone).
void tap_isr() {
    const Tap t = g_st.bus_tap;
    if (t == nullptr) return;
    const std::uint16_t istr = reg::usb_istr();
    if (istr & reg::kUsbIstrReset) t(BusEvent::Reset, nullptr);
    if (istr & reg::kUsbIstrSusp) t(BusEvent::Suspend, nullptr);
    if (istr & reg::kUsbIstrWkup) t(BusEvent::Resume, nullptr);
    if (!(istr & reg::kUsbIstrCtr) || (istr & reg::kUsbIstrEpId) != 0 || !(istr & reg::kUsbIstrDir)) return;
    const std::uint16_t ep0 = reg::usb_ep0r();
    if (!(ep0 & reg::kUsbEpCtrRx) || !(ep0 & reg::kUsbEpSetup)) return;
    const std::uint32_t rx = reg::usb_pma16((reg::usb_btable() & 0xFFF8u) + 4) & 0x3FEu;   // ADDR0_RX
    std::uint8_t p[8];
    for (std::uint32_t i = 0; i < 4; i++) {
        const std::uint16_t w = reg::usb_pma16(rx + 2 * i);
        p[2 * i] = std::uint8_t(w);
        p[2 * i + 1] = std::uint8_t(w >> 8);
    }
    t(BusEvent::Setup, p);
}
#endif

}  // namespace k2::usb

// ---- Interrupts and TinyUSB callbacks (C linkage: named by the vector table / TinyUSB) ----

extern "C" {

// A failed TU_ASSERT halts only when a debugger is attached (DHCSR.C_DEBUGEN), as TinyUSB's own macro does.
[[gnu::noinline]] void k2_tusb_break(void) {
    if (*reinterpret_cast<const volatile std::uint32_t*>(0xE000EDF0u) & 1u) __asm("bkpt #0");
}

// TinyUSB needs a millisecond clock when there is no RTOS.
std::uint32_t tusb_time_millis_api(void) { return k2::systick::millis(); }

// Shared USB/CAN vectors. The USB core raises the low-priority interrupt for everything
// except double-buffered/isochronous CTR (high-priority vector); TinyUSB services both.
void USB_LP_CAN1_RX0_IRQHandler(void) {
    k2::usb::stats.isrs++;
    if (k2::reg::usb_istr() & k2::reg::kUsbIstrReset) k2::usb::stats.resets++;
#if K2_HOST_REPORT
    k2::usb::tap_isr();
#endif
    tud_int_handler(0);
}

void USB_HP_CAN1_TX_IRQHandler(void) { tud_int_handler(0); }

// TinyUSB enables the wake-up vector; nothing routes EXTI18 to it here, but a handler
// must exist because the default one spins forever.
void USBWakeUp_IRQHandler(void) {}

void tud_hid_report_complete_cb(std::uint8_t, const std::uint8_t*, std::uint16_t) { k2::usb::flush(); }

std::uint16_t tud_hid_get_report_cb(std::uint8_t, std::uint8_t, hid_report_type_t, std::uint8_t*, std::uint16_t) {
    return 0;
}

// Host-to-device reports (EP1 OUT / SET_REPORT) go to the remote-control module, which only
// queues them; they are parsed in the main loop. Runs inside tud_task(), not in the ISR.
void tud_hid_set_report_cb(std::uint8_t, std::uint8_t, hid_report_type_t, const std::uint8_t* buffer,
                           std::uint16_t bufsize) {
    k2::usb::on_remote_report(buffer, bufsize, k2::usb::Route::Hid);
}

}  // extern "C"
