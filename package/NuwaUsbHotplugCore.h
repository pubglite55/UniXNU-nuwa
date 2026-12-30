/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Pure state machine for SM8550 PM8550B USBIN/APSD detection (PPID 0x729,
 * registers 0x06/0x0A/0x0B, read-only) and DWC3 D+ pull-up gating.
 *
 * Ported from the BC1.2 CDP work in wh1stl3/UniXNU-nuwa
 * (package/nuwa-usb-debug/NuwaUsbHotplugCore.h), adapted for our QcomDwc3
 * device-role gate:
 *   - the state names and register bits are kept identical (SDP byte 0x01,
 *     CDP 0x04, DCP 0x08, VBUS bit 0x02, APSD_DONE 0x01);
 *   - no PM8550B register is ever written (only observer reads);
 *   - D+ is allowed up only after APSD_DONE and at least 500 ms from the
 *     first VBUS observation, with an 800 ms fail-open timeout;
 *   - a pure DCP without forcePullup stays in WallDcp (never connects);
 *   - an invalid SPMI sample fails open to HostData except when a pure DCP
 *     was already classified or HostData is already active.
 *
 * All time values are monotonic milliseconds. C11 and C++17 compatible. */
#ifndef NUWA_USB_HOTPLUG_CORE_H
#define NUWA_USB_HOTPLUG_CORE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    kNuwaHpUnplugged = 0,
    kNuwaHpWaitApsd = 1,
    kNuwaHpHostData = 2,
    kNuwaHpWallDcp = 3
};

enum {
    kNuwaHpActNone = 0,
    kNuwaHpActDisconnect = 1, /* stop the device role / release D+ */
    kNuwaHpActConnect = 2     /* allow the device role / pull D+ up */
};

/* PM8550B SCPQ_USB, PPID 0x729 (SID 7, peripheral 0x29): observer registers. */
#define NUWA_USB_PMIC_PPID 0x729u
#define NUWA_USB_PMIC_REG_VBUS 0x06u
#define NUWA_USB_PMIC_REG_APSD_DONE 0x0Au
#define NUWA_USB_PMIC_REG_APSD_RESULT 0x0Bu
#define NUWA_USB_PMIC_VBUS_BIT 0x02u       /* 0x06 bit 1: USBIN_PLUGIN */
#define NUWA_USB_PMIC_APSD_DONE_BIT 0x01u  /* 0x0A bit 0: APSD_DTC_STATUS_DONE */
#define NUWA_USB_PMIC_RES_SDP_BIT 0x01u    /* 0x0B bit 0: SDP */
#define NUWA_USB_PMIC_RES_CDP_BIT 0x04u    /* 0x0B bit 2: CDP */
#define NUWA_USB_PMIC_RES_DCP_BIT 0x08u    /* 0x0B bit 3: DCP */
#define NUWA_USB_VBUS_DROP_POLLS 3u        /* 3 polls to ignore VBUS glitches */
#define NUWA_USB_APSD_MIN_MS 500u          /* minimum wait before D+ pull-up */
#define NUWA_USB_APSD_TIMEOUT_MS 800u      /* fail-open timeout waiting for APSD_DONE */
#define NUWA_USB_APSD_WAIT_POLL_MS 40u     /* poll period while WaitApsd */
#define NUWA_USB_APSD_WALL_POLL_MS 120u    /* poll period while WallDcp/Unplugged */

typedef struct {
    uint32_t state;
    uint64_t apsdStartMs;
    uint8_t lastVbus;
    uint8_t lastApsdDone;
    uint8_t lastApsdResult;
    uint8_t forcePullup;
    uint8_t vbusDropStreak;
    uint32_t attachCnt;
    uint32_t unplugCnt;
    uint32_t dcpCnt;
    uint32_t polls;
    uint32_t timeouts;
    uint32_t readErrors;
} NuwaUsbHpMachine;

typedef struct {
    uint8_t valid;       /* 1 when all three observer reads succeeded and matched */
    uint8_t vbus;        /* decoded VBUS present */
    uint8_t apsdDone;    /* decoded APSD_DONE */
    uint8_t apsdResult;  /* 0x0B byte (SDP/CDP/DCP bits) */
    uint8_t pureDcp;     /* DCP and neither SDP nor CDP */
} NuwaUsbPmicSample;

static inline int nuwa_usb_apsd_is_pure_dcp(uint8_t apsdResult)
{
    return ((apsdResult & NUWA_USB_PMIC_RES_DCP_BIT) != 0u) &&
           ((apsdResult & (NUWA_USB_PMIC_RES_SDP_BIT | NUWA_USB_PMIC_RES_CDP_BIT)) == 0u);
}

static inline int nuwa_usb_apsd_is_cdp(uint8_t apsdResult)
{
    return (apsdResult & NUWA_USB_PMIC_RES_CDP_BIT) != 0u;
}

static inline int nuwa_usb_apsd_is_sdp(uint8_t apsdResult)
{
    return (apsdResult & NUWA_USB_PMIC_RES_SDP_BIT) != 0u;
}

static inline void nuwa_usb_pmic_parse(uint8_t reg06, uint8_t reg0a, uint8_t reg0b, NuwaUsbPmicSample *sample)
{
    if (!sample) return;
    sample->valid = 1u;
    sample->vbus = (reg06 & NUWA_USB_PMIC_VBUS_BIT) ? 1u : 0u;
    sample->apsdDone = (reg0a & NUWA_USB_PMIC_APSD_DONE_BIT) ? 1u : 0u;
    sample->apsdResult = reg0b;
    sample->pureDcp = (uint8_t)nuwa_usb_apsd_is_pure_dcp(reg0b);
}

static inline void nuwa_usb_pmic_invalid(NuwaUsbPmicSample *sample)
{
    if (!sample) return;
    sample->valid = 0u;
    sample->vbus = 0u;
    sample->apsdDone = 0u;
    sample->apsdResult = 0u;
    sample->pureDcp = 0u;
}

static inline void nuwa_usb_hp_init(NuwaUsbHpMachine *m, int forcePullup)
{
    if (!m) return;
    m->state = kNuwaHpUnplugged;
    m->apsdStartMs = 0;
    m->lastVbus = 0;
    m->lastApsdDone = 0;
    m->lastApsdResult = 0;
    m->forcePullup = forcePullup ? 1u : 0u;
    m->vbusDropStreak = 0;
    m->attachCnt = 0;
    m->unplugCnt = 0;
    m->dcpCnt = 0;
    m->polls = 0;
    m->timeouts = 0;
    m->readErrors = 0;
}

/* Reset only the session state (called when leaving the device role) keeping counters. */
static inline void nuwa_usb_hp_detach(NuwaUsbHpMachine *m)
{
    if (!m) return;
    if (m->state == kNuwaHpHostData) m->unplugCnt++;
    m->state = kNuwaHpUnplugged;
    m->apsdStartMs = 0;
    m->vbusDropStreak = 0;
    m->lastVbus = 0;
    m->lastApsdDone = 0;
    m->lastApsdResult = 0;
}

static inline uint32_t nuwa_usb_hp_step(NuwaUsbHpMachine *m, const NuwaUsbPmicSample *sample, uint64_t nowMs)
{
    if (!m) return kNuwaHpActNone;
    m->polls++;

    if (!sample || !sample->valid) {
        m->readErrors++;
        m->lastVbus = 0;
        m->lastApsdDone = 0;
        m->lastApsdResult = 0;
        m->vbusDropStreak = 0;
        /* A broken read fails open for a normal data port. Never pull D+ up
         * while a pure wall charger was classified or the host link is up. */
        if (m->state == kNuwaHpWallDcp || m->state == kNuwaHpHostData) return kNuwaHpActNone;
        m->state = kNuwaHpHostData;
        m->apsdStartMs = 0;
        m->attachCnt++;
        return kNuwaHpActConnect;
    }

    m->lastVbus = sample->vbus;
    m->lastApsdDone = sample->apsdDone;
    m->lastApsdResult = sample->apsdResult;

    if (!sample->vbus) {
        if (m->state != kNuwaHpUnplugged) {
            const int wasHost = m->state == kNuwaHpHostData;
            if (wasHost) {
                if (m->vbusDropStreak < 255u) m->vbusDropStreak++;
                if (m->vbusDropStreak < NUWA_USB_VBUS_DROP_POLLS) return kNuwaHpActNone;
            }
            m->state = kNuwaHpUnplugged;
            m->apsdStartMs = 0;
            m->vbusDropStreak = 0;
            m->unplugCnt++;
            return wasHost ? kNuwaHpActDisconnect : kNuwaHpActNone;
        }
        m->vbusDropStreak = 0;
        return kNuwaHpActNone;
    }

    m->vbusDropStreak = 0;
    if (m->state == kNuwaHpUnplugged) {
        m->state = kNuwaHpWaitApsd;
        m->apsdStartMs = nowMs;
    }

    if (m->state == kNuwaHpHostData) return kNuwaHpActNone;

    if (m->state == kNuwaHpWallDcp) {
        /* Diagnostics: allow an explicit force to override an earlier DCP verdict. */
        if (m->forcePullup) {
            m->state = kNuwaHpHostData;
            m->attachCnt++;
            return kNuwaHpActConnect;
        }
        return kNuwaHpActNone;
    }

    /* WaitApsd */
    const uint64_t elapsed = nowMs >= m->apsdStartMs ? nowMs - m->apsdStartMs : 0u;
    const int timedOut = elapsed >= NUWA_USB_APSD_TIMEOUT_MS;
    if (!sample->apsdDone && !timedOut) return kNuwaHpActNone;

    if (sample->apsdDone && !m->forcePullup && sample->pureDcp) {
        m->state = kNuwaHpWallDcp;
        m->dcpCnt++;
        return kNuwaHpActNone;
    }

    /* 500 ms minimum SE0/settle window before D+ is pulled up, even when
     * APSD_DONE is already set (warm reboot / stale status). */
    if (!timedOut && elapsed < NUWA_USB_APSD_MIN_MS) return kNuwaHpActNone;
    if (timedOut && !sample->apsdDone) m->timeouts++;

    m->state = kNuwaHpHostData;
    m->attachCnt++;
    return kNuwaHpActConnect;
}

static inline uint32_t nuwa_usb_hp_poll_ms(const NuwaUsbHpMachine *m)
{
    if (m && m->state == kNuwaHpWaitApsd) return NUWA_USB_APSD_WAIT_POLL_MS;
    return NUWA_USB_APSD_WALL_POLL_MS;
}

#ifdef __cplusplus
}
#endif
#endif
