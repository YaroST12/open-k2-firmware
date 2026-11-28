// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The FUSB302 error-bit decoding (k2/pd/fusb_err.hpp): counters from the read-to-clear interrupt registers and STATUS1,
// and the VCONN trip decision.
#include "k2/pd/fusb_err.hpp"
#include "test_util.h"

using namespace k2::pd;
using namespace k2::pd::fusberr;

int main() {
    // INTERRUPT (0x42): I_COLLISION bit 1, I_ALERT bit 3; the other bits count nothing.
    {
        Tracker t;
        t.interrupt(0x00);
        t.interrupt(0x10 | 0x40 | 0x01);   // I_CRC_CHK, I_ACTIVITY, I_BC_LVL
        CHECK_EQ(t.n.collisions, 0);
        CHECK_EQ(t.n.alerts, 0);
        t.interrupt(kIntCollision);
        t.interrupt(kIntCollision | kIntAlert);
        CHECK_EQ(t.n.collisions, 2);
        CHECK_EQ(t.n.alerts, 1);
    }
    // INTERRUPTA (0x3E): each read that shows I_RETRYFAIL is one event (read-to-clear); TXSENT / HARDRST count nothing.
    {
        Tracker t;
        t.interrupta(0x04 | 0x01);
        CHECK_EQ(t.n.retry_fail, 0);
        t.interrupta(kIntaRetryFail);
        t.interrupta(kIntaRetryFail | 0x04);
        CHECK_EQ(t.n.retry_fail, 2);
    }
    // STATUS1 RX_FULL is a level: one count per rising edge, however many reads see it.
    {
        Tracker t;
        t.status1(0x20);
        t.status1(kSt1RxFull);
        t.status1(kSt1RxFull);
        t.status1(kSt1RxFull | 0x08);
        CHECK_EQ(t.n.rx_full, 1);
        t.status1(0x20);
        t.status1(kSt1RxFull);
        CHECK_EQ(t.n.rx_full, 2);
    }
    // Saturation: a counter stops at 0xFFFF instead of wrapping to 0.
    {
        Tracker t;
        t.n.collisions = 0xFFFE;
        t.interrupt(kIntCollision);
        t.interrupt(kIntCollision);
        CHECK_EQ(t.n.collisions, 0xFFFF);
        t.n.tx_timeout = 0xFFFF;
        t.tx_timeout();
        CHECK_EQ(t.n.tx_timeout, 0xFFFF);
    }
    // The VCONN trip decision: nothing while VCONN is off; OVRTEMP wins over OCP; the latched I_OCP_TEMP alone means OCP
    // (the chip has already opened the switch, so STATUS1 may no longer show the overcurrent).
    {
        CHECK_EQ(int(vconn_fault(false, true, kSt1Ocp | kSt1OvrTemp)), int(VconnFault::None));
        CHECK_EQ(int(vconn_fault(true, false, 0x28)), int(VconnFault::None));
        CHECK_EQ(int(vconn_fault(true, false, kSt1Ocp)), int(VconnFault::Ocp));
        CHECK_EQ(int(vconn_fault(true, true, 0x28)), int(VconnFault::Ocp));
        CHECK_EQ(int(vconn_fault(true, false, kSt1OvrTemp)), int(VconnFault::OverTemp));
        CHECK_EQ(int(vconn_fault(true, true, kSt1Ocp | kSt1OvrTemp)), int(VconnFault::OverTemp));
    }
    // Trip counters: one per trip, by kind.
    {
        Tracker t;
        t.trip(VconnFault::Ocp);
        t.trip(VconnFault::OverTemp);
        t.trip(VconnFault::Ocp);
        t.trip(VconnFault::None);
        CHECK_EQ(t.n.vconn_ocp, 2);
        CHECK_EQ(t.n.vconn_ovrtemp, 1);
    }
    // OCPreg: the 800 mA range, 6/8 of it = 600 mA nominal.
    CHECK_EQ(kOcpReg, 0x0D);
    CHECK_EQ(ocp_ma(kOcpReg), 600);
    CHECK_EQ(ocp_ma(0x0F), 800);
    CHECK_EQ(ocp_ma(0x07), 80);
    CHECK_EQ(ocp_ma(0x08), 100);
    return test_report("test_fusb_err");
}
