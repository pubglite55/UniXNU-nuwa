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
    NUWA_FLASH_REG_THERM_THRSH2 = 0x78u,
    NUWA_FLASH_REG_THERM_THRSH1 = 0x7au,
    NUWA_FLASH_REG_TORCH_CLAMP = 0xedu,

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
    uint8_t initialized;
    uint8_t torch_on;
    uint16_t torch_ma;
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

static inline int nuwa_flash_read_status(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8) return -22;
    int rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS1, &d->status1);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS2, &d->status2);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_STATUS3, &d->status3);
    if (rc) d->last_rc = rc;
    return rc;
}

/* Probe revision/type/subtype, record status and program the combined-LED torch clamp. */
static inline int nuwa_flash_probe_and_init(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    d->initialized = 0u;
    d->torch_on = 0u;
    d->torch_ma = 0u;
    d->last_rc = 0;
    int rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_REVISION, &d->revision);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_TYPE, &d->type);
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_SUBTYPE, &d->subtype);
    if (!rc) rc = nuwa_flash_read_status(d);
    if (rc) { d->last_rc = rc; return rc; }
    if (d->type != NUWA_FLASH_TYPE_VAL || d->subtype != NUWA_FLASH_SUBTYPE_4CH_VAL) {
        d->last_rc = -19;
        return -19;
    }
    rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_TORCH_CLAMP, 0x7fu, NUWA_FLASH_TORCH_CLAMP);
    if (rc) { d->last_rc = rc; return rc; }
    d->initialized = 1u;
    return 0;
}

/* Driver torch disable path: SW strobe off, clear the two LED channels, drop MODULE_EN when idle. */
static inline int nuwa_flash_torch_off(nuwa_flash_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    if (!d->initialized) return -19;
    int rc = 0;
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch), NUWA_FLASH_STROBE_SW_VAL);
    }
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK, 0u);
    uint8_t chan_en = 0;
    if (!rc) rc = d->bus.read8(d->bus.ctx, NUWA_FLASH_REG_CHAN_EN, &chan_en);
    if (!rc && (chan_en & (uint8_t)~NUWA_FLASH_DUAL_CHAN_MASK) == 0u) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, NUWA_FLASH_MODULE_EN_BIT, 0u);
    }
    if (!rc) rc = nuwa_flash_read_status(d);
    if (!rc) {
        d->torch_on = 0u;
        d->torch_ma = 0u;
    } else {
        d->last_rc = rc;
    }
    return rc;
}

/* Torch mode follows qcom_flash_led_brightness_set(): 5 mA IRES, no safety timer, SW strobe. */
static inline int nuwa_flash_torch_set(nuwa_flash_dev_t *d, uint32_t current_ma) {
    if (!d || !d->bus.read8 || !d->bus.write8) return -22;
    if (!d->initialized) return -19;
    if (current_ma == 0u) return nuwa_flash_torch_off(d);
    if (current_ma > NUWA_FLASH_TORCH_MAX_MA) current_ma = NUWA_FLASH_TORCH_MAX_MA;
    const uint8_t itarget = nuwa_flash_itarget_code(current_ma, NUWA_FLASH_TORCH_CHANNELS, NUWA_FLASH_TORCH_IRES_UA);

    /* 1-2. Disable SW strobe channels and the module before reprogramming. */
    int rc = 0;
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch), NUWA_FLASH_STROBE_SW_VAL);
    }
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK, 0u);
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, NUWA_FLASH_MODULE_EN_BIT, 0u);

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
    if (!rc) rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_MODULE_EN, NUWA_FLASH_MODULE_EN_BIT, NUWA_FLASH_MODULE_EN_BIT);
    if (!rc) {
        rc = nuwa_flash_masked_write(d, NUWA_FLASH_REG_CHAN_EN, (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK,
                                     (uint8_t)NUWA_FLASH_DUAL_CHAN_MASK);
    }
    for (unsigned ch = 0; ch < NUWA_FLASH_TORCH_CHANNELS && !rc; ++ch) {
        rc = d->bus.write8(d->bus.ctx, (uint8_t)(NUWA_FLASH_REG_CHAN_STROBE_BASE + ch), NUWA_FLASH_STROBE_SW_VAL);
    }
    if (rc) {
        d->last_rc = rc;
        return rc;
    }
    if (nuwa_flash_read_status(d)) {
        return d->last_rc;
    }
    d->torch_on = 1u;
    d->torch_ma = (uint16_t)current_ma;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_FLASH_CORE_H */
