/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host tests of the pure BC1.2/APSD hot-plug state machine (package/NuwaUsbHotplugCore.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaUsbHotplugCore.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static NuwaUsbPmicSample sample(uint8_t r6, uint8_t rA, uint8_t rB)
{
    NuwaUsbPmicSample s;
    memset(&s, 0, sizeof s);
    nuwa_usb_pmic_parse(r6, rA, rB, &s);
    return s;
}

int main(void)
{
    CHECK(NUWA_USB_PMIC_PPID == 0x729u);
    CHECK(NUWA_USB_PMIC_REG_VBUS == 0x06u && NUWA_USB_PMIC_REG_APSD_DONE == 0x0Au && NUWA_USB_PMIC_REG_APSD_RESULT == 0x0Bu);
    CHECK(NUWA_USB_PMIC_VBUS_BIT == 0x02u && NUWA_USB_PMIC_APSD_DONE_BIT == 0x01u);
    CHECK(NUWA_USB_PMIC_RES_SDP_BIT == 0x01u && NUWA_USB_PMIC_RES_CDP_BIT == 0x04u && NUWA_USB_PMIC_RES_DCP_BIT == 0x08u);
    CHECK(NUWA_USB_APSD_MIN_MS == 500u && NUWA_USB_APSD_TIMEOUT_MS == 800u && NUWA_USB_VBUS_DROP_POLLS == 3u);

    /* Parsing follows the live wave1 sample r06=02 r0a=01 r0b=01 (SDP). */
    NuwaUsbPmicSample s = sample(0x02, 0x01, 0x01);
    CHECK(s.valid && s.vbus && s.apsdDone && nuwa_usb_apsd_is_sdp(s.apsdResult) && !nuwa_usb_apsd_is_cdp(s.apsdResult) && !s.pureDcp);
    s = sample(0x02, 0x01, 0x04);
    CHECK(s.vbus && s.apsdDone && nuwa_usb_apsd_is_cdp(s.apsdResult) && !s.pureDcp);
    s = sample(0x02, 0x01, 0x08);
    CHECK(s.vbus && s.apsdDone && !nuwa_usb_apsd_is_sdp(s.apsdResult) && !nuwa_usb_apsd_is_cdp(s.apsdResult) && s.pureDcp);
    s = sample(0x02, 0x01, 0x09);  /* SDP|DCP set: not pure DCP */
    CHECK(!s.pureDcp);
    s = sample(0x02, 0x01, 0x0c);  /* CDP|DCP set: not pure DCP */
    CHECK(!s.pureDcp && nuwa_usb_apsd_is_cdp(s.apsdResult));
    s = sample(0x00, 0x01, 0x08);  /* VBUS bit clear (0x02 is bit 1, 0x01 is not VBUS) */
    CHECK(!s.vbus);
    s = sample(0x02, 0x00, 0x08);
    CHECK(!s.apsdDone && s.pureDcp);
    s = sample(0xff, 0xff, 0xff);
    CHECK(s.vbus && s.apsdDone && !s.pureDcp);

    NuwaUsbHpMachine m;
    uint32_t act;

    /* SDP: WaitApsd until APSD_DONE, then hold D+ until the 500 ms settle window. */
    nuwa_usb_hp_init(&m, 0);
    const NuwaUsbPmicSample vbusWait = sample(0x02, 0x00, 0x00);
    const NuwaUsbPmicSample sdpDone = sample(0x02, 0x01, 0x01);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 1000) == kNuwaHpActNone);
    CHECK(m.state == kNuwaHpWaitApsd && nuwa_usb_hp_poll_ms(&m) == NUWA_USB_APSD_WAIT_POLL_MS);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 1100) == kNuwaHpActNone);
    CHECK(m.state == kNuwaHpWaitApsd && m.lastVbus == 1 && m.lastApsdDone == 1 && m.lastApsdResult == 0x01);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 1499) == kNuwaHpActNone);
    CHECK(m.attachCnt == 0);
    act = nuwa_usb_hp_step(&m, &sdpDone, 1500);
    CHECK(act == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.attachCnt == 1 && m.polls == 4);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 1600) == kNuwaHpActNone && m.state == kNuwaHpHostData);
    CHECK(nuwa_usb_hp_poll_ms(&m) == NUWA_USB_APSD_WALL_POLL_MS);

    /* CDP: same 500 ms gate, classified CDP from 0x0B bit 2. */
    nuwa_usb_hp_init(&m, 0);
    const NuwaUsbPmicSample cdpDone = sample(0x02, 0x01, 0x04);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 0) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &cdpDone, 100) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &cdpDone, 499) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &cdpDone, 500) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.attachCnt == 1);

    /* Timeout with no APSD_DONE: fail open to HostData at 800 ms. */
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 200) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 999) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 1000) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.timeouts == 1 && m.attachCnt == 1);

    /* Pure DCP: no D+ pull-up ever; state becomes WallDcp as soon as APSD_DONE says DCP. */
    nuwa_usb_hp_init(&m, 0);
    const NuwaUsbPmicSample dcpDone = sample(0x02, 0x01, 0x08);
    const NuwaUsbPmicSample dcpWait = sample(0x02, 0x00, 0x08);
    CHECK(nuwa_usb_hp_step(&m, &dcpWait, 0) == kNuwaHpActNone);
    CHECK(m.state == kNuwaHpWaitApsd);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 100) == kNuwaHpActNone);
    CHECK(m.state == kNuwaHpWallDcp && m.dcpCnt == 1 && m.attachCnt == 0);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 1000) == kNuwaHpActNone && m.state == kNuwaHpWallDcp);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 5000) == kNuwaHpActNone && m.attachCnt == 0);
    CHECK(nuwa_usb_hp_poll_ms(&m) == NUWA_USB_APSD_WALL_POLL_MS);
    /* An invalid read while classified as DCP must not pull D+ up. */
    NuwaUsbPmicSample bad;
    nuwa_usb_pmic_invalid(&bad);
    CHECK(nuwa_usb_hp_step(&m, &bad, 5100) == kNuwaHpActNone && m.state == kNuwaHpWallDcp && m.readErrors == 1);
    /* an explicit force overrides an earlier DCP verdict */
    m.forcePullup = 1;
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 5200) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.attachCnt == 1);

    /* Force also allows DCP to connect, still respecting the 500 ms settle. */
    nuwa_usb_hp_init(&m, 1);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 0) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 100) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 499) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &dcpDone, 500) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.dcpCnt == 0);

    /* Wave1b sequence representative: SDP -> HostData, two VBUS-low glitches ignored, third disconnects. */
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 0) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 500) == kNuwaHpActConnect && m.state == kNuwaHpHostData);
    const NuwaUsbPmicSample vbusOff = sample(0x00, 0x00, 0x00);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 600) == kNuwaHpActNone && m.state == kNuwaHpHostData && m.vbusDropStreak == 1);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 720) == kNuwaHpActNone && m.state == kNuwaHpHostData && m.vbusDropStreak == 2);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 840) == kNuwaHpActNone && m.state == kNuwaHpHostData && m.vbusDropStreak == 0);  /* glitch reset */
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 960) == kNuwaHpActNone && m.vbusDropStreak == 1);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 1080) == kNuwaHpActNone && m.vbusDropStreak == 2);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 1200) == kNuwaHpActDisconnect && m.state == kNuwaHpUnplugged && m.unplugCnt == 1 && m.vbusDropStreak == 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 1320) == kNuwaHpActNone && m.state == kNuwaHpUnplugged);
    /* re-attach starts cleanly and connects after APSD_DONE + 500 ms */
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 1400) == kNuwaHpActNone && m.state == kNuwaHpWaitApsd);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 1500) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 1900) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.attachCnt == 2);

    /* VBUS drop in WaitApsd resets to Unplugged without an action. */
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 0) == kNuwaHpActNone && m.state == kNuwaHpWaitApsd);
    CHECK(nuwa_usb_hp_step(&m, &vbusOff, 100) == kNuwaHpActNone && m.state == kNuwaHpUnplugged && m.unplugCnt == 1);

    /* Invalid SPMI reads fail open from Unplugged/WaitApsd, and do not disconnect HostData. */
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &bad, 0) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.readErrors == 1 && m.attachCnt == 1);
    CHECK(nuwa_usb_hp_step(&m, &bad, 100) == kNuwaHpActNone && m.state == kNuwaHpHostData && m.readErrors == 2);
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 0) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &bad, 100) == kNuwaHpActConnect && m.state == kNuwaHpHostData && m.readErrors == 1);

    /* Detach helper clears the session state but preserves counters. */
    nuwa_usb_hp_detach(&m);
    CHECK(m.state == kNuwaHpUnplugged && m.unplugCnt == 1 && m.attachCnt == 1 && m.polls >= 2 && m.vbusDropStreak == 0);

    /* Backwards timestamp (wrap/skew) does not connect early or underflow. */
    nuwa_usb_hp_init(&m, 0);
    CHECK(nuwa_usb_hp_step(&m, &vbusWait, 10000) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 9000) == kNuwaHpActNone && m.state == kNuwaHpWaitApsd);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 10499) == kNuwaHpActNone);
    CHECK(nuwa_usb_hp_step(&m, &sdpDone, 10500) == kNuwaHpActConnect && m.state == kNuwaHpHostData);

    printf("PASS usb hotplug: %u checks\n", checks);
    return 0;
}
