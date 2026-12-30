/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Freestanding pure-C11/C++17 Qualcomm PM8550B High-Voltage Haptics (HAP525_HV) register core for Xiaomi 13 Pro (nuwa).
 * Register map verified against Qualcomm SM8550 (kalama) qcom-hv-haptics.c and Xiaomi 13 Pro (nuwa-sm8550.dtsi):
 *   SID 7, PPID 0x7f0 = HAPTICS_CFG (0xf000), PPID 0x7f1 = HAPTICS_PATTERN (0xf100), PPID 0x7f2 = HAPTICS_HBOOST (0xf200).
 *   nuwa LRA (&pm8550b_haptics): qcom,lra-period-us = 7692 (0x0602 = 1538 * 5 us, ~130.0 Hz, f0 default 132, range 120..140 Hz),
 *   qcom,vmax-mv = 1650 (33 * 50 mV HV steps), CL_BRAKE + WF_SINE, brake pattern [0xff, 0x3f, 0x1f].
 * Pure bus-callback design so host ASan+UBSan tests drive the exact same code against a PM8550B register model. */
#ifndef NUWA_HAPTICS_CORE_H
#define NUWA_HAPTICS_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    /* SPMI PPIDs on SM8550 PM8550B (SID 7). */
    NUWA_HAP_PPID_CFG = 0x7f0u,
    NUWA_HAP_PPID_PTN = 0x7f1u,
    NUWA_HAP_PPID_HBST = 0x7f2u,

    /* HAPTICS_CFG (0xf000) registers. */
    NUWA_HAP_CFG_REV1 = 0x00u,
    NUWA_HAP_CFG_REV2 = 0x01u,
    NUWA_HAP_CFG_TYPE = 0x04u,
    NUWA_HAP_CFG_SUBTYPE = 0x05u,
    NUWA_HAP_CFG_STATUS_DATA_MSB = 0x09u,
    NUWA_HAP_CFG_STATUS_DATA_LSB = 0x0Au,
    NUWA_HAP_CFG_HPWR_INTF = 0x0Bu,
    NUWA_HAP_CFG_FAULT_STATUS = 0x0Cu,
    NUWA_HAP_CFG_HW_CONFIG = 0x0Du,
    NUWA_HAP_CFG_LRA_IMPEDANCE = 0x0Eu,
    NUWA_HAP_CFG_EN_CTL = 0x46u,
    NUWA_HAP_CFG_VMAX = 0x48u,
    NUWA_HAP_CFG_DRV_WF_SEL = 0x49u,
    NUWA_HAP_CFG_TRIG_PRIORITY = 0x4Bu,
    NUWA_HAP_CFG_SPMI_PLAY = 0x4Cu,
    NUWA_HAP_CFG_SWR_ACCESS = 0x4Eu,
    NUWA_HAP_CFG_BRAKE_MODE_CFG = 0x50u,
    NUWA_HAP_CFG_TLRA_OL_HIGH = 0x5Cu,
    NUWA_HAP_CFG_TLRA_OL_LOW = 0x5Du,
    NUWA_HAP_CFG_DRV_DUTY_CFG = 0x60u,
    NUWA_HAP_CFG_AUTORES_CFG = 0x63u,
    NUWA_HAP_CFG_FAULT_CLR = 0x66u,
    NUWA_HAP_CFG_VMAX_HDRM = 0x67u,
    NUWA_HAP_CFG_VSET_CFG = 0x68u,
    NUWA_HAP_CFG_MOD_STATUS_SEL = 0x70u,
    NUWA_HAP_CFG_MOD_STATUS_XT = 0x71u,
    NUWA_HAP_CFG_CAL_EN = 0x72u,
    NUWA_HAP_CFG_HPWR_INTF_CTL = 0x80u,

    /* HAPTICS_PATTERN (0xf100) registers. */
    NUWA_HAP_PTN_REV2 = 0x01u,
    NUWA_HAP_PTN_DIRECT_PLAY = 0x26u,
    NUWA_HAP_PTN_PTRN1_TLRA_MSB = 0x30u,
    NUWA_HAP_PTN_PTRN1_TLRA_LSB = 0x31u,
    NUWA_HAP_PTN_PTRN1_CFG = 0x34u, /* 8 samples x 3 bytes = 24 bytes (0x34..0x4B) */
    NUWA_HAP_PTN_BRAKE_AMP = 0x70u, /* 8 bytes (0x70..0x77) */

    /* HAPTICS_HBOOST (0xf200) registers (read-only audit). */
    NUWA_HAP_HBST_REV1 = 0x00u,
    NUWA_HAP_HBST_REV2 = 0x01u,
    NUWA_HAP_HBST_STATUS4 = 0x0Bu,
    NUWA_HAP_HBST_HW_CTRL_FOLLOW = 0x41u,
    NUWA_HAP_HBST_VREG_EN = 0x46u,
    NUWA_HAP_HBST_CLAMP = 0x70u,

    /* Hardware revisions (HAP525_HV = PM8550B). */
    NUWA_HAP_CFG_V4 = 0x04u,
    NUWA_HAP_PTN_V4 = 0x04u,

    /* Bitfields. */
    NUWA_HAP_HPWR_STATUS_MASK = 0x03u,
    NUWA_HAP_HPWR_DISABLED = 0x00u,
    NUWA_HAP_HPWR_READY = 0x03u,
    NUWA_HAP_HV_DRIVER_BIT = 1u << 1,
    NUWA_HAP_SWR_IGNORE_BIT = 1u << 4,
    NUWA_HAP_EN_BIT = 1u << 7,
    NUWA_HAP_PLAY_EN_BIT = 1u << 7,
    NUWA_HAP_BRAKE_EN_BIT = 1u << 3,
    NUWA_HAP_PAT_SRC_DIRECT = 1u,
    NUWA_HAP_PAT_SRC_PATTERN1 = 2u,
    NUWA_HAP_WF_SINE = 1u,
    NUWA_HAP_DRV_WF_MASK = 0x13u,
    NUWA_HAP_BRAKE_CL = 1u << 6,
    NUWA_HAP_BRAKE_CFG_MASK = 0xCFu,
    NUWA_HAP_AUTORES_EN_BIT = 1u << 7,
    NUWA_HAP_FAULT_CLR_ALL = 0x07u,
    NUWA_HAP_CAL_RC_CLK_MASK = 0x0Cu,
    NUWA_HAP_CAL_RC_CLK_AUTO = 0x04u,
    NUWA_HAP_CLAMP_5V_BIT = 1u << 0,

    /* Scaling & Xiaomi 13 Pro (nuwa-sm8550.dtsi) factory LRA calibration constants. */
    NUWA_HAP_VMAX_HV_STEP_MV = 50u,
    NUWA_HAP_VMAX_MV_STEP_MV = 32u,
    NUWA_HAP_TLRA_STEP_US = 5u,
    NUWA_HAP_TLRA_MAX_US = 20475u,
    NUWA_HAP_LRA_PERIOD_US = 7692u,      /* nuwa DTS qcom,lra-period-us = 7692 (~130.0 Hz, 0x0602) */
    NUWA_HAP_TAP_PERIOD_US = 7692u,      /* resonant 130 Hz PATTERN1 period (8 samples = 61.5 ms) */
    NUWA_HAP_NOMINAL_VMAX_MV = 1650u,    /* nuwa DTS qcom,vmax-mv = 1650 RMS baseline */
    NUWA_HAP_MAX_DIRECT_VMAX_MV = 2200u, /* continuous direct-play HV peak cap (44 * 50 mV, 1.33x DTS RMS, well below 5 V clamp) */
    NUWA_HAP_MAX_STREAM_VMAX_MV = 2200u, /* real-time CoreHaptics/Actuator stream HV peak cap (crisp balanced level on 1010 LRA) */
    NUWA_HAP_MAX_TAP_VMAX_MV = 3600u,    /* short 61 ms PATTERN1 transient tap ceiling (matches factory 0xe10 peak) */
    NUWA_HAP_MAX_SINE_AMP = 0x7Fu,       /* 2's complement signed 8-bit positive max for WF_SINE */
    NUWA_HAP_MIN_DURATION_MS = 10u,
    NUWA_HAP_MAX_DURATION_MS = 2000u,
    NUWA_HAP_HPWR_SETTLE_POLLS = 10u,
    NUWA_HAP_BRAKE_WAIT_POLLS = 12u,
};

typedef enum {
    NUWA_HAP_BLK_CFG = 0,
    NUWA_HAP_BLK_PTN = 1,
    NUWA_HAP_BLK_HBST = 2,
} nuwa_hap_block_t;

typedef struct {
    int (*read8)(void *ctx, nuwa_hap_block_t blk, uint8_t reg, uint8_t *val);
    int (*write8)(void *ctx, nuwa_hap_block_t blk, uint8_t reg, uint8_t val);
    void (*sleep_us)(void *ctx, uint32_t us);
    void *ctx;
} nuwa_hap_bus_t;

typedef struct {
    nuwa_hap_bus_t bus;
    uint8_t cfg_rev1;
    uint8_t cfg_rev2;
    uint8_t cfg_type;
    uint8_t cfg_subtype;
    uint8_t ptn_rev2;
    uint16_t hbst_rev;
    uint8_t is_hv;
    uint8_t clamp_5v;
    uint8_t has_hbst;
    uint8_t initialized;
    uint8_t last_fault;
    uint8_t streaming;
    uint8_t cur_amp;
    uint32_t pulses_ok;
    uint32_t taps_ok;
    uint32_t errors;
} nuwa_hap_dev_t;

static inline uint16_t nuwa_hap_encode_tlra(uint32_t period_us) {
    if (period_us < NUWA_HAP_TLRA_STEP_US) period_us = NUWA_HAP_TLRA_STEP_US;
    if (period_us > NUWA_HAP_TLRA_MAX_US) period_us = NUWA_HAP_TLRA_MAX_US;
    return (uint16_t)((period_us / NUWA_HAP_TLRA_STEP_US) & 0x0FFFu);
}

static inline uint8_t nuwa_hap_encode_vmax(uint32_t vmax_mv, uint32_t cap_mv, uint8_t is_hv, uint8_t clamp_5v) {
    const uint32_t step = is_hv ? NUWA_HAP_VMAX_HV_STEP_MV : NUWA_HAP_VMAX_MV_STEP_MV;
    if (vmax_mv > cap_mv) vmax_mv = cap_mv;
    if (clamp_5v && vmax_mv > 5000u) vmax_mv = 5000u;
    uint32_t code = vmax_mv / step;
    if (code > 0xFFu) code = 0xFFu;
    return (uint8_t)code;
}

static inline uint32_t nuwa_hap_clamp_duration_ms(uint32_t duration_ms) {
    if (duration_ms < NUWA_HAP_MIN_DURATION_MS) return NUWA_HAP_MIN_DURATION_MS;
    if (duration_ms > NUWA_HAP_MAX_DURATION_MS) return NUWA_HAP_MAX_DURATION_MS;
    return duration_ms;
}

static inline uint8_t nuwa_hap_strength_to_amp(uint32_t strength_milli) {
    if (strength_milli == 0u) return 0u;
    if (strength_milli > 1000u) strength_milli = 1000u;
    uint32_t amp = (strength_milli * NUWA_HAP_MAX_SINE_AMP + 500u) / 1000u;
    if (amp == 0u) amp = 1u;
    if (amp > NUWA_HAP_MAX_SINE_AMP) amp = NUWA_HAP_MAX_SINE_AMP;
    return (uint8_t)amp;
}

static inline int nuwa_hap_masked_write(nuwa_hap_dev_t *d, nuwa_hap_block_t blk, uint8_t reg, uint8_t mask, uint8_t val) {
    uint8_t cur = 0;
    int rc = d->bus.read8(d->bus.ctx, blk, reg, &cur);
    if (rc) return rc;
    uint8_t next = (uint8_t)((cur & (uint8_t)~mask) | (val & mask));
    return d->bus.write8(d->bus.ctx, blk, reg, next);
}

static inline int nuwa_hap_module_enable(nuwa_hap_dev_t *d, uint8_t en) {
    return d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_EN_CTL, en ? (uint8_t)NUWA_HAP_EN_BIT : (uint8_t)0u);
}

static inline int nuwa_hap_toggle_enable(nuwa_hap_dev_t *d) {
    d->bus.sleep_us(d->bus.ctx, 100u);
    int rc = nuwa_hap_module_enable(d, 0u);
    if (rc) return rc;
    d->bus.sleep_us(d->bus.ctx, 100u);
    return nuwa_hap_module_enable(d, 1u);
}

static inline int nuwa_hap_check_hpwr(nuwa_hap_dev_t *d) {
    for (unsigned i = 0; i < NUWA_HAP_HPWR_SETTLE_POLLS; ++i) {
        uint8_t val = 0;
        int rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_HPWR_INTF, &val);
        if (rc) return rc;
        val &= NUWA_HAP_HPWR_STATUS_MASK;
        if (val == NUWA_HAP_HPWR_DISABLED || val == NUWA_HAP_HPWR_READY) return 0;
        d->bus.sleep_us(d->bus.ctx, 1000u);
    }
    (void)nuwa_hap_toggle_enable(d);
    return -16; /* EBUSY */
}

static inline int nuwa_hap_set_vmax(nuwa_hap_dev_t *d, uint32_t vmax_mv, uint32_t cap_mv) {
    const uint8_t code = nuwa_hap_encode_vmax(vmax_mv, cap_mv, d->is_hv, d->clamp_5v);
    int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_VMAX, code);
    if (rc) return rc;
    return nuwa_hap_check_hpwr(d);
}

static inline int nuwa_hap_wait_brake_done(nuwa_hap_dev_t *d) {
    for (unsigned i = 0; i < NUWA_HAP_BRAKE_WAIT_POLLS; ++i) {
        d->bus.sleep_us(d->bus.ctx, NUWA_HAP_LRA_PERIOD_US / 2u);
        uint8_t val = 0;
        int rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_HPWR_INTF, &val);
        if (rc) return rc;
        if ((val & NUWA_HAP_HPWR_STATUS_MASK) == NUWA_HAP_HPWR_DISABLED) return 0;
    }
    return nuwa_hap_toggle_enable(d);
}

/* Probe revisions, verify HAP525_HV (PM8550B), and apply nuwa 130 Hz / 2200 mV LRA + brake + PATTERN1 configuration.
 * Leaves module disabled (HAPTICS_EN = 0) on return so standby current is zero. */
static inline int nuwa_hap_probe_and_init(nuwa_hap_dev_t *d) {
    if (!d || !d->bus.read8 || !d->bus.write8 || !d->bus.sleep_us) return -22;
    d->initialized = 0;

    int rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_REV1, &d->cfg_rev1);
    if (rc) return -101;
    rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_REV2, &d->cfg_rev2);
    if (rc) return -102;
    rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_TYPE, &d->cfg_type);
    if (rc) return -103;
    rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SUBTYPE, &d->cfg_subtype);
    if (rc) return -104;
    rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_REV2, &d->ptn_rev2);
    if (rc) return -105;

    if (d->cfg_rev2 != NUWA_HAP_CFG_V4 || d->ptn_rev2 != NUWA_HAP_PTN_V4) return -106;

    if (d->has_hbst) {
        uint8_t r1 = 0, r2 = 0, clamp = 0;
        if (d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_REV1, &r1) == 0 &&
            d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_REV2, &r2) == 0) {
            d->hbst_rev = (uint16_t)(((uint16_t)r2 << 8) | r1);
        }
        if (d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_CLAMP, &clamp) == 0) {
            d->clamp_5v = (clamp & NUWA_HAP_CLAMP_5V_BIT) ? 1u : 0u;
        }
    }

    uint8_t hw_cfg = 0;
    rc = d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_HW_CONFIG, &hw_cfg);
    if (rc) return -107;
    d->is_hv = (hw_cfg & NUWA_HAP_HV_DRIVER_BIT) ? 1u : 0u;

    /* Ensure stopped before modifying configuration, and prevent SoundWire slave from masking SPMI play. */
    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY, 0u);
    if (rc) return -108;
    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SWR_ACCESS, 0u);
    if (rc) return -108;
    rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_TRIG_PRIORITY,
                               NUWA_HAP_SWR_IGNORE_BIT, NUWA_HAP_SWR_IGNORE_BIT);
    if (rc) return -108;
    rc = nuwa_hap_module_enable(d, 0u);
    if (rc) return -109;

    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_STATUS, &d->last_fault);
    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_CLR, NUWA_HAP_FAULT_CLR_ALL);
    if (rc) return -110;

    /* Default operating VMAX = 2200 mV HV peak (44 * 50 mV; 1.33x nuwa 1650 mV RMS baseline). */
    rc = nuwa_hap_set_vmax(d, NUWA_HAP_MAX_DIRECT_VMAX_MV, NUWA_HAP_MAX_DIRECT_VMAX_MV);
    if (rc) return -111;

    /* Sine drive waveform in 2's complement format. */
    rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_DRV_WF_SEL, NUWA_HAP_DRV_WF_MASK, NUWA_HAP_WF_SINE);
    if (rc) return -112;

    /* Closed-loop sine braking + brake samples [ff 3f 1f]. */
    rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_BRAKE_MODE_CFG,
                               NUWA_HAP_BRAKE_CFG_MASK, NUWA_HAP_BRAKE_CL | NUWA_HAP_WF_SINE);
    if (rc) return -113;
    static const uint8_t kBrake[8] = {0xFFu, 0x3Fu, 0x1Fu, 0u, 0u, 0u, 0u, 0u};
    for (uint8_t i = 0; i < 8u; ++i) {
        rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, (uint8_t)(NUWA_HAP_PTN_BRAKE_AMP + i), kBrake[i]);
        if (rc) return -114;
    }

    /* Auto RC clock calibration + Xiaomi 13 Pro open-loop LRA period (7692 us -> 0x0602, ~130 Hz). */
    rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_CAL_EN,
                               NUWA_HAP_CAL_RC_CLK_MASK, NUWA_HAP_CAL_RC_CLK_AUTO);
    if (rc) return -115;
    const uint16_t tlra = nuwa_hap_encode_tlra(NUWA_HAP_LRA_PERIOD_US);
    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_TLRA_OL_HIGH, (uint8_t)((tlra >> 8) & 0x0Fu));
    if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_TLRA_OL_LOW, (uint8_t)(tlra & 0xFFu));
    if (rc) return -116;

    /* Preload resonant 130 Hz PATTERN1 symmetric 8-sample tap waveform. */
    const uint16_t tap_tlra = nuwa_hap_encode_tlra(NUWA_HAP_TAP_PERIOD_US);
    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_PTRN1_TLRA_MSB, (uint8_t)((tap_tlra >> 8) & 0x0Fu));
    if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_PTRN1_TLRA_LSB, (uint8_t)(tap_tlra & 0xFFu));
    if (rc) return -117;

    static const uint16_t kTapAmp[8] = {0x01Fu, 0x03Fu, 0x05Fu, 0x07Fu, 0x17Fu, 0x15Fu, 0x13Fu, 0x11Fu};
    for (uint8_t i = 0; i < 8u; ++i) {
        const uint8_t base = (uint8_t)(NUWA_HAP_PTN_PTRN1_CFG + i * 3u);
        rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, base, 0u);
        if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, (uint8_t)(base + 1u), (uint8_t)((kTapAmp[i] >> 8) & 0x01u));
        if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, (uint8_t)(base + 2u), (uint8_t)(kTapAmp[i] & 0xFFu));
        if (rc) return -118;
    }

    d->initialized = 1u;
    return 0;
}

static inline int nuwa_hap_stop(nuwa_hap_dev_t *d) {
    if (!d || !d->bus.write8) return -22;
    int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY, 0u);
    if (!rc) rc = nuwa_hap_wait_brake_done(d);
    int rc2 = nuwa_hap_module_enable(d, 0u);
    return rc ? rc : rc2;
}

/* Crisp ~62 ms resonant tactile tap using PATTERN1 symmetric waveform (strength_milli: 1..1000). */
static inline int nuwa_hap_play_tap(nuwa_hap_dev_t *d, uint32_t strength_milli) {
    if (!d || !d->initialized) return -19;
    if (strength_milli == 0u) return 0;
    if (strength_milli > 1000u) strength_milli = 1000u;

    uint32_t vmax_mv = (strength_milli * NUWA_HAP_MAX_TAP_VMAX_MV) / 1000u;
    if (vmax_mv < 600u) vmax_mv = 600u;

    int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_CLR, NUWA_HAP_FAULT_CLR_ALL);
    if (!rc) rc = nuwa_hap_set_vmax(d, vmax_mv, NUWA_HAP_MAX_TAP_VMAX_MV);
    if (!rc) rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_AUTORES_CFG, NUWA_HAP_AUTORES_EN_BIT, 0u);
    if (!rc) rc = nuwa_hap_module_enable(d, 1u);
    if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY,
                                (uint8_t)(NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_PAT_SRC_PATTERN1));
    if (rc) {
        d->errors += 1u;
        (void)nuwa_hap_stop(d);
        return rc;
    }

    /* 8 samples x 7692 us = 61.5 ms + 5 ms margin. */
    d->bus.sleep_us(d->bus.ctx, 66500u);

    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY, NUWA_HAP_PAT_SRC_PATTERN1);
    if (!rc) rc = nuwa_hap_wait_brake_done(d);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_STATUS, &d->last_fault);
    int rc2 = nuwa_hap_module_enable(d, 0u);
    if (rc || rc2) {
        d->errors += 1u;
        return rc ? rc : rc2;
    }
    d->taps_ok += 1u;
    return 0;
}

typedef struct {
    uint8_t hpwr_intf;
    uint8_t fault_status;
    uint8_t en_ctl;
    uint8_t vmax;
    uint8_t spmi_play;
    uint8_t drv_duty;
    uint8_t vmax_hdrm;
    uint8_t vset_cfg;
    uint8_t hbst_status4;
    uint8_t hbst_follow;
    uint8_t hbst_vreg_en;
    uint8_t lra_imp;
    uint8_t mod_src;
    uint8_t trig_prio;
    uint8_t swr_acc;
    uint8_t drv_wf;
    uint8_t ptn_direct;
    uint8_t hpwr_ctl;
} nuwa_hap_diag_t;

static inline void nuwa_hap_read_diag(nuwa_hap_dev_t *d, nuwa_hap_diag_t *out) {
    if (!d || !out || !d->bus.read8) return;
    out->hpwr_intf = 0u; out->fault_status = 0u; out->en_ctl = 0u; out->vmax = 0u;
    out->spmi_play = 0u; out->drv_duty = 0u; out->vmax_hdrm = 0u; out->vset_cfg = 0u;
    out->hbst_status4 = 0u; out->hbst_follow = 0u; out->hbst_vreg_en = 0u;
    out->lra_imp = 0u; out->mod_src = 0u; out->trig_prio = 0u; out->swr_acc = 0u;
    out->drv_wf = 0u; out->ptn_direct = 0u; out->hpwr_ctl = 0u;
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_HPWR_INTF, &out->hpwr_intf);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_STATUS, &out->fault_status);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_EN_CTL, &out->en_ctl);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_VMAX, &out->vmax);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY, &out->spmi_play);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_DRV_DUTY_CFG, &out->drv_duty);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_VMAX_HDRM, &out->vmax_hdrm);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_VSET_CFG, &out->vset_cfg);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_LRA_IMPEDANCE, &out->lra_imp);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_TRIG_PRIORITY, &out->trig_prio);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SWR_ACCESS, &out->swr_acc);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_DRV_WF_SEL, &out->drv_wf);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_HPWR_INTF_CTL, &out->hpwr_ctl);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_DIRECT_PLAY, &out->ptn_direct);
    if (d->bus.write8) {
        (void)d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_MOD_STATUS_XT, 0u);
        (void)d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_MOD_STATUS_SEL, 5u);
        (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_STATUS_DATA_LSB, &out->mod_src);
    }
    if (d->has_hbst) {
        (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_STATUS4, &out->hbst_status4);
        (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_HW_CTRL_FOLLOW, &out->hbst_follow);
        (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_HBST, NUWA_HAP_HBST_VREG_EN, &out->hbst_vreg_en);
    }
}

/* Arbitrary duration DIRECT_PLAY buzz (strength_milli: 1..1000, duration_ms clamped 10..2000 ms, hard VMAX <= 2200 mV). */
static inline int nuwa_hap_play_direct_diag(nuwa_hap_dev_t *d, uint32_t strength_milli, uint32_t duration_ms, nuwa_hap_diag_t *mid_diag) {
    if (!d || !d->initialized) return -19;
    if (strength_milli == 0u) return 0;

    const uint8_t amp = nuwa_hap_strength_to_amp(strength_milli);
    const uint32_t ms = nuwa_hap_clamp_duration_ms(duration_ms);

    int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_CLR, NUWA_HAP_FAULT_CLR_ALL);
    if (!rc) rc = nuwa_hap_set_vmax(d, NUWA_HAP_MAX_DIRECT_VMAX_MV, NUWA_HAP_MAX_DIRECT_VMAX_MV);
    if (!rc) rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_AUTORES_CFG,
                                        NUWA_HAP_AUTORES_EN_BIT, NUWA_HAP_AUTORES_EN_BIT);
    if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_DIRECT_PLAY, amp);
    if (!rc) rc = nuwa_hap_module_enable(d, 1u);
    if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY,
                                (uint8_t)(NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT));
    if (rc) {
        d->errors += 1u;
        (void)nuwa_hap_stop(d);
        return rc;
    }

    if (mid_diag && ms >= 20u) {
        d->bus.sleep_us(d->bus.ctx, 20000u);
        nuwa_hap_read_diag(d, mid_diag);
        if (ms > 20u) d->bus.sleep_us(d->bus.ctx, (ms - 20u) * 1000u);
    } else {
        d->bus.sleep_us(d->bus.ctx, ms * 1000u);
        if (mid_diag) nuwa_hap_read_diag(d, mid_diag);
    }

    rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY,
                       (uint8_t)(NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT));
    if (!rc) rc = nuwa_hap_wait_brake_done(d);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_STATUS, &d->last_fault);
    int rc2 = nuwa_hap_module_enable(d, 0u);
    if (rc || rc2) {
        d->errors += 1u;
        return rc ? rc : rc2;
    }
    d->pulses_ok += 1u;
    return 0;
}

static inline int nuwa_hap_play_direct(nuwa_hap_dev_t *d, uint32_t strength_milli, uint32_t duration_ms) {
    return nuwa_hap_play_direct_diag(d, strength_milli, duration_ms, NULL);
}

/* Non-blocking real-time DIRECT_PLAY stream start or live amplitude update (amp: 1..0x7F, 2200 mV HV-LRA). */
static inline int nuwa_hap_stream_start_or_update(nuwa_hap_dev_t *d, uint8_t amp) {
    if (!d || !d->initialized) return -19;
    if (amp == 0u) return 0;
    if (amp > NUWA_HAP_MAX_SINE_AMP) amp = NUWA_HAP_MAX_SINE_AMP;

    if (!d->streaming) {
        int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_CLR, NUWA_HAP_FAULT_CLR_ALL);
        if (!rc) rc = nuwa_hap_set_vmax(d, NUWA_HAP_MAX_STREAM_VMAX_MV, NUWA_HAP_MAX_STREAM_VMAX_MV);
        if (!rc) rc = nuwa_hap_masked_write(d, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_AUTORES_CFG,
                                            NUWA_HAP_AUTORES_EN_BIT, NUWA_HAP_AUTORES_EN_BIT);
        if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_DIRECT_PLAY, amp);
        if (!rc) rc = nuwa_hap_module_enable(d, 1u);
        if (!rc) rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY,
                                    (uint8_t)(NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT));
        if (rc) {
            d->errors += 1u;
            (void)nuwa_hap_stop(d);
            d->streaming = 0u;
            d->cur_amp = 0u;
            return rc;
        }
        d->streaming = 1u;
        d->cur_amp = amp;
        d->pulses_ok += 1u;
        return 0;
    }

    if (amp != d->cur_amp) {
        int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_PTN, NUWA_HAP_PTN_DIRECT_PLAY, amp);
        if (rc) {
            d->errors += 1u;
            return rc;
        }
        d->cur_amp = amp;
    }
    return 0;
}

/* Crisp closed-loop brake shutdown when the Actuator stream goes silent past its hold deadline. */
static inline int nuwa_hap_stream_stop(nuwa_hap_dev_t *d) {
    if (!d || !d->initialized) return -19;
    if (!d->streaming) return 0;

    int rc = d->bus.write8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_SPMI_PLAY,
                           (uint8_t)(NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT));
    if (!rc) rc = nuwa_hap_wait_brake_done(d);
    (void)d->bus.read8(d->bus.ctx, NUWA_HAP_BLK_CFG, NUWA_HAP_CFG_FAULT_STATUS, &d->last_fault);
    int rc2 = nuwa_hap_module_enable(d, 0u);
    d->streaming = 0u;
    d->cur_amp = 0u;
    if (rc || rc2) {
        d->errors += 1u;
        return rc ? rc : rc2;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_HAPTICS_CORE_H */
