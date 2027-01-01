// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Freestanding C11 register core for the Xiaomi 13 Pro (nuwa) PM8550 dual-LED flashlight
// (qcom,pm8350c-flash-led / qcom,spmi-flash-led 4-channel, SPMI SID 1 peripheral 0xee00, PPID 0x1ee).
// Register layout matches Linux drivers/leds/flash/leds-qcom-flash.c mvflash_4ch_regs and
// nuwa stock DTS qcom,flash_led@ee00 (flash_0/1 + torch_0/1 + switch_2 mask 0x03).
#ifndef NUWA_FLASH_CORE_H
#define NUWA_FLASH_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    /* SPMI PMIC arbiter v7 PPID for SID 1, peripheral page 0xee (0xee00). */
    NUWA_FLASH_PPID = 0x1eeu,

    /* 4-channel flash LED register map (leds-qcom-flash.c mvflash_4ch_regs). */
    NUWA_FLASH_REG_REVISION = 0x00u,
    NUWA_FLASH_REG_TYPE = 0x04u,
    NUWA_FLASH_REG_SUBTYPE = 0x05u,
    NUWA_FLASH_REG_STATUS1 = 0x06u,
    NUWA_FLASH_REG_STATUS2 = 0x07u,
    NUWA_FLASH_REG_STATUS3 = 0x09u,
    NUWA_FLASH_REG_CHAN_TIMER_BASE = 0x3eu,   /* + channel (0..3) */
    NUWA_FLASH_REG_ITARGET_BASE = 0x42u,      /* + channel (0..3) */
    NUWA_FLASH_REG_MODULE_EN = 0x46u,
    NUWA_FLASH_REG_IRESOLUTION = 0x49u,
    NUWA_FLASH_REG_CHAN_STROBE_BASE = 0x4au,  /* + channel (0..3) */
    NUWA_FLASH_REG_CHAN_EN = 0x4eu,
    NUWA_FLASH_REG_MITIGATION_SW = 0x65u,
    NUWA_FLASH_LMH_TRIGGER_MA = 1000u,
    NUWA_FLASH_LMH_SETTLE_US = 500u,
    NUWA_FLASH_FLASH_MAX_MA = 1500u,
    NUWA_FLASH_DEFAULT_MS = 200u,
    NUWA_FLASH_MAX_MS = 1280u,
    NUWA_FLASH_REG_THERM_THRSH2 = 0x78u,
    NUWA_FLASH_REG_THERM_THRSH1 = 0x7au,
    NUWA_FLASH_REG_TORCH_CLAMP = 0xedu,
    NUWA_FLASH_REG_INT_RT_STS = 0x10u,
    NUWA_FLASH_REG_INT_LATCHED_CLR = 0x14u,

    NUWA_FLASH_TYPE_VAL = 0x18u,
    NUWA_FLASH_SUBTYPE_4CH_VAL = 0x07u,
    NUWA_FLASH_REVISION_V0P1 = 0x01u,

    NUWA_FLASH_MODULE_EN_BIT = 0x80u,
    NUWA_FLASH_TIMER_EN_BIT = 0x80u,
    NUWA_FLASH_STROBE_SW_VAL = 0x01u,         /* SW strobe, level trigger, active high */
    NUWA_FLASH_IRES_FLASH = 0u,               /* 12.5 mA step */
    NUWA_FLASH_IRES_TORCH = 1u,               /* 5 mA step */

    /* Mainline nuwa &pm8550_flash led-0: led-sources = <1>, <2>, led-max-microamp = 500000. */
    NUWA_FLASH_DUAL_CHAN_MASK = 0x03u,
    NUWA_FLASH_TORCH_CHANNELS = 2u,
    NUWA_FLASH_TORCH_MAX_MA = 500u,
    NUWA_FLASH_TORCH_IRES_UA = 5000u,
    NUWA_FLASH_FLASH_IRES_UA = 12500u,
    NUWA_FLASH_TORCH_CLAMP = 49u,             /* ((500000 / 2) / 5000) - 1 */

    /* STATUS2 bits (4-channel). */
    NUWA_FLASH_STS_VPH_LOW = 1u << 0,
    NUWA_FLASH_STS_BCL_IBAT = 1u << 1,
    NUWA_FLASH_STS_BOB_ILIM_S1 = 1u << 2,
    NUWA_FLASH_STS_BOB_ILIM_S2 = 1u << 3,
    NUWA_FLASH_STS_OTST2 = 1u << 4,
    NUWA_FLASH_STS_OTST1 = 1u << 5,
    NUWA_FLASH_STS_BOB_THM_OVERLOAD = 1u << 6,

    /* INT_RT_STS / INT_LATCHED_CLR bits (leds-qcom-flash.c, QcomPmicFlash). */
    NUWA_FLASH_IRQ_FAULT_BIT = 1u << 0,
    NUWA_FLASH_IRQ_RAMP_DOWN_DONE_BIT = 1u << 3,
    NUWA_FLASH_IRQ_RAMP_UP_DONE_BIT = 1u << 4,
    NUWA_FLASH_IRQ_ALL_MASK = (1u << 0) | (1u << 3) | (1u << 4),

    /* Decoded hardware fault flags (NUWA_FLASH_FAULT_*). */
    NUWA_FLASH_FAULT_NONE = 0u,
    NUWA_FLASH_FAULT_SHORT_CIRCUIT = 1u << 0,
    NUWA_FLASH_FAULT_OVER_TEMP = 1u << 1,
    NUWA_FLASH_FAULT_OVER_CURRENT = 1u << 2,
    NUWA_FLASH_FAULT_VPH_LOW = 1u << 3,
    NUWA_FLASH_FAULT_TIMEOUT = 1u << 4,
    NUWA_FLASH_FAULT_IRQ_LATCHED = 1u << 5,
    NUWA_FLASH_FAULT_BOB_OVERLOAD = 1u << 6,
};

typedef struct {
    int (*read8)(void *ctx, uint8_t reg, uint8_t *val);
    int (*write8)(void *ctx, uint8_t reg, uint8_t val);
    void (*sleep_us)(void *ctx, uint32_t us);
    void *ctx;
} nuwa_flash_bus_t;

typedef struct {
    nuwa_flash_bus_t bus;
    uint8_t revision;
    uint8_t type;
    uint8_t subtype;
    uint8_t status1;
    uint8_t status2;
    uint8_t status3;
    uint8_t int_rt_sts;
    uint8_t fault_flags;
    uint8_t initialized;
    uint8_t torch_on;
    uint16_t torch_ma;
    uint16_t strobe_ma, strobe_duration_ms, resume_ma;
    uint8_t strobe_on, lmh_owned, off_pending;
    int last_rc;
} nuwa_flash_dev_t;

static inline int nuwa_flash_masked_write(nuwa_flash_dev_t *d, uint8_t reg, uint8_t mask, uint8_t value) {
    uint8_t old = 0;
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    int rc = d->bus.read8(d->bus.ctx, reg, &old);
    if (rc) return rc;
    const uint8_t next = (uint8_t)((old & (uint8_t)~mask) | (value & mask));
    return d->bus.write8(d->bus.ctx, reg, next);
}

/* leds-qcom-flash set_flash_current(): divide current across channels and encode ITARGET. */
static inline uint8_t nuwa_flash_itarget_code(uint32_t current_ma, uint32_t chan_count, uint32_t ires_ua) {
    if (!chan_count || !ires_ua) return 0u;
    const uint32_t itarg_ua = (current_ma * 1000u) / chan_count + 1u;
    uint32_t code = itarg_ua > ires_ua ? (itarg_ua / ires_ua - 1u) : 0u;
    if (code > 0x7fu) code = 0x7fu;
    return (uint8_t)code;
}

/* Decode STATUS1/2/3 + INT_RT_STS into NUWA_FLASH_FAULT_* flags (4-ch layout,
 * torch channels 0/1). Mirrors leds-qcom-flash / QcomPmicFlash bit positions. */
static inline uint8_t nuwa_flash_decode_faults(uint8_t s1, uint8_t s2, uint8_t s3, uint8_t int_rt) {
    uint8_t faults = (uint8_t)NUWA_FLASH_FAULT_NONE;
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS; ++ch) {
        if (s1 & (uint8_t)(0x03u << (ch * 2u))) faults |= (uint8_t)NUWA_FLASH_FAULT_SHORT_CIRCUIT;
        if (s3 & (uint8_t)(1u << (ch * 2u))) faults |= (uint8_t)NUWA_FLASH_FAULT_TIMEOUT;
    }
    if (s2 & (uint8_t)(NUWA_FLASH_STS_OTST1 | NUWA_FLASH_STS_OTST2 | NUWA_FLASH_STS_BOB_THM_OVERLOAD))
        faults |= (uint8_t)NUWA_FLASH_FAULT_OVER_TEMP;
    if (s2 & (uint8_t)NUWA_FLASH_STS_BOB_THM_OVERLOAD)
        faults |= (uint8_t)NUWA_FLASH_FAULT_BOB_OVERLOAD;
    if (s2 & (uint8_t)(NUWA_FLASH_STS_BCL_IBAT | NUWA_FLASH_STS_BOB_ILIM_S1 | NUWA_FLASH_STS_BOB_ILIM_S2))
        faults |= (uint8_t)NUWA_FLASH_FAULT_OVER_CURRENT;
    if (s2 & (uint8_t)NUWA_FLASH_STS_VPH_LOW)
        faults |= (uint8_t)NUWA_FLASH_FAULT_VPH_LOW;
    if (int_rt & (uint8_t)NUWA_FLASH_IRQ_FAULT_BIT)
        faults |= (uint8_t)NUWA_FLASH_FAULT_IRQ_LATCHED;
    return faults;
}

static inline int nuwa_flash_read_status(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8) return -22;
    uint8_t s1 = 0u, s2 = 0u, s3 = 0u, rt = 0u;
    int rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS1, &s1);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS2, &s2);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS3, &s3);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_INT_RT_STS, &rt);
    if (rc) { d->last_rc = rc; return rc; }
    d->status1 = s1;
    d->status2 = s2;
    d->status3 = s3;
    d->int_rt_sts = rt;
    d->fault_flags = nuwa_flash_decode_faults(s1, s2, s3, rt);
    return 0;
}

/* Hardware fault policy for torch: any decoded thermal/electrical protection
 * flag refuses a new torch-on and aborts an active torch. nuwa has no verified
 * qcom,thermal-derate-current table, so over-temperature is handled by a safe
 * shutdown instead of inventing a derated mA value. Over-current/timeout/IRQ
 * flags are captured in fault_flags but not used as a hard block. */
static inline int nuwa_flash_fault_rc(uint8_t faults) {
    if (faults & (uint8_t)(NUWA_FLASH_FAULT_SHORT_CIRCUIT | NUWA_FLASH_FAULT_BOB_OVERLOAD)) return -5;  /* -EIO */
    if (faults & (uint8_t)(NUWA_FLASH_FAULT_VPH_LOW | NUWA_FLASH_FAULT_OVER_TEMP)) return -11;          /* -EAGAIN */
    return 0;
}

/* Force the dual torch channels off: SW strobe idle, CHAN_EN bits cleared,
 * ITARGET/timer zeroed, MODULE_EN cleared only when no other channel remains.
 * Safe before `initialized` is set (probe boot-off) and from error paths. */
static inline int nuwa_flash_shutdown(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    d->off_pending = 1u;
    d->resume_ma = 0u;
    /* Never disarm a running safety timer until both channels read back off. */
    int rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, NUWA_FLASH_DUAL_CHAN_MASK, 0u);
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch),
                           (uint8_t)NUWA_FLASH_STROBE_SW_VAL);
    }
    uint8_t chan_en = 0u;
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_CHAN_EN, &chan_en);
    if (!rc && (chan_en & NUWA_FLASH_DUAL_CHAN_MASK)) rc = -5;
    if (!rc && d->lmh_owned) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MITIGATION_SW, 1u, 0u);
        if (!rc) d->lmh_owned = 0u;
    }
    if (!rc && (chan_en & (uint8_t)~NUWA_FLASH_DUAL_CHAN_MASK) == 0u) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, (uint8_t)NUWA_FLASH_MODULE_EN_BIT, 0u);
    }
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = nuwa_flash_masked_write(d, (uint8_t)(NUWA_FLASH_REG_ITARGET_BASE + ch), 0x7fu, 0u);
    }
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_TIMER_BASE + ch), 0u);
    }
    if (rc) { d->last_rc = rc; return rc; }
    d->torch_on = 0u;
    d->torch_ma = 0u;
    d->off_pending = d->strobe_on = 0u;
    d->strobe_ma = d->strobe_duration_ms = 0u;
    if (nuwa_flash_read_status(d)) return d->last_rc;
    return 0;
}

/* Best-effort safe shutdown after an error/fault; only clears reported torch
 * state when the shutdown writes actually succeeded. */
static inline int nuwa_flash_abort_locked(nuwa_flash_dev_t *d, int reason_rc) {
    const int off_rc = nuwa_flash_shutdown(d);
    if (!off_rc) {
        d->torch_on = 0u;
        d->torch_ma = 0u;
    }
    d->last_rc = off_rc ? off_rc : reason_rc;
    return reason_rc;
}

/* Clear latched fault IRQ bits (INT_LATCHED_CLR 0x14) and re-read status. */
static inline int nuwa_flash_clear_faults(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    int rc = nuwa_flash_shutdown(d);
    if (rc) return rc;
    rc = d->bus.write8(d->bus.ctx, NUWA_FLASH_REG_INT_LATCHED_CLR, (uint8_t)NUWA_FLASH_IRQ_ALL_MASK);
    if (rc) { d->last_rc = rc; return rc; }
    return nuwa_flash_read_status(d);
}

/* Probe revision/type/subtype, force a safe boot-off, clear latched faults and
 * program the combined-LED torch clamp. */
static inline int nuwa_flash_probe_and_init(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    d->initialized = 0u;
    d->torch_on = 0u;
    d->torch_ma = 0u;
    d->last_rc = 0;
    d->int_rt_sts = 0u;
    d->fault_flags = (uint8_t)NUWA_FLASH_FAULT_NONE;
    int rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_REVISION, &d->revision);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_TYPE, &d->type);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_SUBTYPE, &d->subtype);
    if (rc) { d->last_rc = rc; return rc; }
    if (d->type != NUWA_FLASH_TYPE_VAL || d->subtype != NUWA_FLASH_SUBTYPE_4CH_VAL) {
        d->last_rc = -19;
        return -19;
    }
    /* Hardware may have been left lit by a previous OS/bootloader: force off before programming. */
    rc = nuwa_flash_shutdown(d);
    if (rc) { d->last_rc = rc; return rc; }
    (void)d->bus.write8(d->bus.ctx, NUWA_FLASH_REG_INT_LATCHED_CLR, (uint8_t)NUWA_FLASH_IRQ_ALL_MASK);
    (void)nuwa_flash_read_status(d);
    rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_TORCH_CLAMP, 0x7fu, (uint8_t)NUWA_FLASH_TORCH_CLAMP);
    if (rc) { d->last_rc = rc; return rc; }
    if (nuwa_flash_read_status(d)) return d->last_rc;
    d->initialized = 1u;
    return 0;
}

/* Driver torch disable path: SW strobe off, clear the two LED channels, drop MODULE_EN when idle. */
static inline int nuwa_flash_torch_off(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    if (!d->initialized) return -19;
    return nuwa_flash_shutdown(d);
}

/* Torch mode follows qcom_flash_led_brightness_set(): 5 mA IRES, no safety timer, SW strobe. */
static inline int nuwa_flash_torch_set(nuwa_flash_dev_t *d, uint32_t current_ma) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    if (!d->initialized) return -19;
    if (current_ma == 0u) return nuwa_flash_torch_off(d);
    if (d->strobe_on || d->off_pending) return -16;

    int rc = nuwa_flash_read_status(d);
    if (rc) return rc;
    int fault_rc = nuwa_flash_fault_rc(d->fault_flags);
    if (fault_rc) return nuwa_flash_abort_locked(d, fault_rc);

    if (current_ma > NUWA_FLASH_TORCH_MAX_MA) current_ma = NUWA_FLASH_TORCH_MAX_MA;
    const uint8_t itarget = nuwa_flash_itarget_code(current_ma, NUWA_FLASH_TORCH_CHANNELS, NUWA_FLASH_TORCH_IRES_UA);

    /* 1-2. Disable SW strobe channels and the module before reprogramming. */
    rc = 0;
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch),
                           (uint8_t)NUWA_FLASH_STROBE_SW_VAL);
    }
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK, 0u);
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, (uint8_t)NUWA_FLASH_MODULE_EN_BIT, 0u);

    /* 3. set_flash_current(TORCH_MODE): ITARGET per channel, then IRESOLUTION bits. */
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_ITARGET_BASE + ch), itarget);
    }
    if (!rc) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_IRESOLUTION,
                                     (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK,
                                     (uint8_t)(NUWA_FLASH_IRES_TORCH * NUWA_FLASH_DUAL_CHAN_MASK));
    }

    /* 4. Torch disables the flash safety timer on both channels. */
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_TIMER_BASE + ch), 0u);
    }

    /* 5-6. Enable module and SW strobe channels. */
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, (uint8_t)NUWA_FLASH_MODULE_EN_BIT, (uint8_t)NUWA_FLASH_MODULE_EN_BIT);
    if (!rc) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK,
                                     (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK);
    }
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch),
                           (uint8_t)NUWA_FLASH_STROBE_SW_VAL);
    }
    if (rc) return nuwa_flash_abort_locked(d, rc);

    /* Post-enable status check: a protection flag asserted while ramping up must
     * shut the LED down instead of reporting success. */
    if (nuwa_flash_read_status(d)) return nuwa_flash_abort_locked(d, d->last_rc);
    fault_rc = nuwa_flash_fault_rc(d->fault_flags);
    if (fault_rc) return nuwa_flash_abort_locked(d, fault_rc);

    d->torch_on = 1u;
    d->torch_ma = (uint16_t)current_ma;
    return 0;
}

/* PM8550 timer: bit 7 arms the independent cutoff, remaining bits count 10 ms - 1. */
static inline uint8_t nuwa_flash_encode_timer_ms(uint32_t ms) {
    if (!ms) ms = NUWA_FLASH_DEFAULT_MS;
    if (ms < 10u) ms = 10u;
    if (ms > NUWA_FLASH_MAX_MS) ms = NUWA_FLASH_MAX_MS;
    return (uint8_t)(NUWA_FLASH_TIMER_EN_BIT | ((ms + 5u) / 10u - 1u));
}

static inline int nuwa_flash_strobe_monitor(nuwa_flash_dev_t *d) {
    if (!d || !d->initialized) return -19;
    if (d->off_pending) return nuwa_flash_shutdown(d);
    if (!d->strobe_on) return 0;
    int rc = nuwa_flash_read_status(d);
    if (!rc && d->fault_flags) rc = -5;
    return rc ? nuwa_flash_abort_locked(d, rc) : 0;
}

static inline int nuwa_flash_strobe_begin(nuwa_flash_dev_t *d, uint32_t ma, uint32_t ms) {
    if (!d || !d->initialized) return -19;
    if (d->strobe_on || d->off_pending) return -16;
    if (ma < 25u || ma > NUWA_FLASH_FLASH_MAX_MA || ms > NUWA_FLASH_MAX_MS) return -22;
    if (ma >= NUWA_FLASH_LMH_TRIGGER_MA && !d->bus.sleep_us) return -22;
    const uint16_t resume = d->torch_on ? d->torch_ma : 0u;
    const uint8_t timer = nuwa_flash_encode_timer_ms(ms);
    const uint8_t target = nuwa_flash_itarget_code(ma, NUWA_FLASH_TORCH_CHANNELS, NUWA_FLASH_FLASH_IRES_UA);
    int rc = nuwa_flash_shutdown(d);
    if (rc || d->fault_flags) return rc ? rc : -5;
    rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_IRESOLUTION, NUWA_FLASH_DUAL_CHAN_MASK, 0u);
    for (unsigned ch = 0; !rc && ch < NUWA_FLASH_TORCH_CHANNELS; ++ch) {
        uint8_t check = 0u;
        const uint8_t reg = (uint8_t)(NUWA_FLASH_REG_CHAN_TIMER_BASE + ch);
        rc = d->bus.write8(d->bus.ctx, reg, timer);
        if (!rc) rc = d->bus.read8(d->bus.ctx, reg, &check);
        if (!rc && check != timer) rc = -5;
        if (!rc) rc = nuwa_flash_masked_write(d, (uint8_t)(NUWA_FLASH_REG_ITARGET_BASE + ch), 0x7fu, target);
    }
    if (!rc && ma >= NUWA_FLASH_LMH_TRIGGER_MA) {
        uint8_t lmh = 0u;
        rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_MITIGATION_SW, &lmh);
        if (!rc && !(lmh & 1u)) {
            d->lmh_owned = 1u;
            rc = d->bus.write8(d->bus.ctx, NUWA_FLASH_REG_MITIGATION_SW, (uint8_t)(lmh | 1u));
        }
        if (!rc) d->bus.sleep_us(d->bus.ctx, NUWA_FLASH_LMH_SETTLE_US);
    }
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, NUWA_FLASH_MODULE_EN_BIT, NUWA_FLASH_MODULE_EN_BIT);
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, NUWA_FLASH_DUAL_CHAN_MASK, NUWA_FLASH_DUAL_CHAN_MASK);
    if (rc) return nuwa_flash_abort_locked(d, rc);
    d->strobe_on = 1u;
    d->resume_ma = resume;
    d->strobe_ma = (uint16_t)((target + 1u) * 25u);
    d->strobe_duration_ms = (uint16_t)(((timer & 0x7fu) + 1u) * 10u);
    return nuwa_flash_strobe_monitor(d);
}

static inline int nuwa_flash_strobe_complete(nuwa_flash_dev_t *d, int restore) {
    if (!d || !d->initialized) return -19;
    if (d->off_pending) return nuwa_flash_shutdown(d);
    if (!d->strobe_on) return 0;
    const uint16_t resume = d->resume_ma;
    int rc = nuwa_flash_strobe_monitor(d);
    if (rc) return rc;
    rc = nuwa_flash_shutdown(d);
    if (rc || d->fault_flags) return rc ? rc : -5;
    return restore && resume ? nuwa_flash_torch_set(d, resume) : 0;
}

/* Periodic safety check for an active torch (called with the driver lock held):
 * re-reads status and forces the LED off if a protection flag appears.
 * Returns 0 when healthy/off, or the negative fault code after an abort. */
static inline int nuwa_flash_torch_monitor(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    if (!d->initialized) return -19;
    if (!d->torch_on) return 0;
    int rc = nuwa_flash_read_status(d);
    if (rc) return rc;
    const int fault_rc = nuwa_flash_fault_rc(d->fault_flags);
    if (!fault_rc) return 0;
    return nuwa_flash_abort_locked(d, fault_rc);
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_FLASH_CORE_H */
