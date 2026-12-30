/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host-testable WCD938x AMIC1/AMIC5 register and SoundWire capture contract.
 *
 * Mode 0 mirrors the current production AMIC1 path in AudioProbe::micStream()
 * exactly (MICBIAS1 2.75 V, AMIC1 -> ADC1, TXD0 -> SWR_MIC0/DP2 CH1, 1ch).
 *
 * Modes 1 and 2 are opt-in scaffolds for AMIC5/ADC4:
 *   - Analog/digital register offsets and masks come from the Linux wcd938x.h
 *     definitions (MICBIAS4 0x3026, AMIC_CTL 0x345a bit 3, ANA_TX_CH4 0x3011,
 *     TX_ANA_MODE_2_3 0x3411 bits 7:4, DIG_CLK_CTL 0x3409 bit 7).
 *   - The SoundWire slave/master channel assignment (AMIC5 on channel 2,
 *     matching the vendor ADC4 ChMap SWRM_TX3_CH2 hint) and second-decilator
 *     enable contract are NOT hardware-verified. Treat host checks as contract
 *     verification only and require device bring-up before enabling the HAL.
 */
#ifndef NUWA_WCD938X_MIC_H
#define NUWA_WCD938X_MIC_H
#include <stdint.h>
#include "NuwaMicRoute.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { NuwaWcdWrite = 1, NuwaWcdUpdate = 2, NuwaWcdDelayMs = 3 };

typedef struct {
    uint8_t op;
    uint8_t mask;
    uint8_t value;
    uint16_t reg;
    uint16_t delay_ms;
} NuwaWcdStep;

#define NUWA_WCD_MAX_STEPS 96u

typedef struct {
    unsigned mode;
    unsigned channels;
    uint32_t channel_mask;
    uint8_t slave_channel_mask;
    uint8_t master_dp2_channel_mask;
    uint8_t decimator_enable_mask;
    uint8_t decimator0_source;
    uint8_t decimator1_source;
    uint8_t micbias_mask;
    NuwaWcdStep steps[NUWA_WCD_MAX_STEPS];
    unsigned count;
} NuwaWcd938xMicPlan;

/* WCD938x register contract (offsets/masks from Linux wcd938x.h). */
#define NWCD_REG_ANA_MICB1 0x3022u
#define NWCD_REG_ANA_MICB4 0x3026u
#define NWCD_MICB_VOUT_MASK 0x3fu
#define NWCD_MICB_2P75V 0x23u
#define NWCD_MICB_EN_MASK 0xc0u
#define NWCD_MICB_ENABLE 0x40u
#define NWCD_REG_ANA_TX_CH1 0x300eu
#define NWCD_REG_ANA_TX_CH2 0x300fu
#define NWCD_REG_ANA_TX_CH4 0x3011u
#define NWCD_ADC_GAIN_MASK 0x1fu
#define NWCD_ADC1_GAIN 16u
#define NWCD_ADC4_GAIN 16u
#define NWCD_HPF1_INIT_MASK 0x40u
#define NWCD_HPF4_INIT_MASK 0x20u
#define NWCD_REG_CDC_ANA_CLK_CTL 0x3408u
#define NWCD_ANA_TX_DIV2_CLK_EN 0x10u
#define NWCD_ANA_TX_CLK_EN 0x08u
#define NWCD_REG_CDC_DIG_CLK_CTL 0x3409u
#define NWCD_TXD0_CLK_EN 0x10u
#define NWCD_TXD3_CLK_EN 0x80u
#define NWCD_TX_CLK_MASK 0xf0u
#define NWCD_REG_CDC_TX_ANA_MODE_0_1 0x3410u
#define NWCD_REG_CDC_TX_ANA_MODE_2_3 0x3411u
#define NWCD_TXD0_MODE_MASK 0x0fu
#define NWCD_TXD3_MODE_MASK 0xf0u
#define NWCD_TX_ANA_MODE_NORMAL 0x03u
#define NWCD_REG_CDC_ANA_TX_CLK_CTL 0x3417u
#define NWCD_TX_SC_CLK_EN 0x01u
#define NWCD_REG_CDC_REQ_CTL 0x3457u
#define NWCD_REQ_MASK 0x03u
#define NWCD_REQ_FS_4P8 0x02u
#define NWCD_REG_CDC_AMIC_CTL 0x345au
#define NWCD_AMIC1_IN_SEL 0x01u
#define NWCD_AMIC5_IN_SEL 0x08u

/* SoundWire slave/channel contract mirrors production AMIC1 (channel 1) and
 * places AMIC5/ADC4 on channel 2 for the opt-in scaffold. */
#define NWCD_SWR_ADC1_CH_MASK 0x01u
#define NWCD_SWR_AMIC5_CH_MASK 0x02u
#define NWCD_SWR_MASTER_DP2_MASK_MONO 0x01u
#define NWCD_SWR_MASTER_DP2_MASK_DUAL 0x03u
#define NWCD_TX_DECIMATOR_SRC_AMIC1 0x01u
#define NWCD_TX_DECIMATOR_SRC_AMIC5 0x02u
#define NWCD_TX_DECIMATOR_ENABLE_MONO 0x01u
#define NWCD_TX_DECIMATOR_ENABLE_DUAL 0x03u

static inline void nwcd_write(NuwaWcd938xMicPlan *p, uint16_t reg, uint8_t value)
{
    if (p->count < NUWA_WCD_MAX_STEPS) {
        NuwaWcdStep s = {NuwaWcdWrite, 0, value, reg, 0};
        p->steps[p->count++] = s;
    }
}

static inline void nwcd_update(NuwaWcd938xMicPlan *p, uint16_t reg, uint8_t mask, uint8_t value)
{
    if (p->count < NUWA_WCD_MAX_STEPS) {
        NuwaWcdStep s = {NuwaWcdUpdate, mask, (uint8_t)(value & mask), reg, 0};
        p->steps[p->count++] = s;
    }
}

static inline void nwcd_delay(NuwaWcd938xMicPlan *p, uint16_t ms)
{
    if (p->count < NUWA_WCD_MAX_STEPS) {
        NuwaWcdStep s = {NuwaWcdDelayMs, 0, 0, 0, ms};
        p->steps[p->count++] = s;
    }
}

/* Builds the codec register sequence and SoundWire/TX-macro route fields for mode.
 * Returns 1 on success and 0 for null output (invalid modes are sanitized to 0). */
static inline int nuwa_wcd938x_mic_plan(unsigned mode, NuwaWcd938xMicPlan *out)
{
    if (!out) return 0;
    mode = nuwa_mic_mode_sanitize(mode);
    out->mode = mode;
    out->channels = nuwa_mic_channels(mode);
    out->channel_mask = nuwa_mic_channel_mask(mode);
    out->count = 0;
    out->slave_channel_mask = 0;
    out->master_dp2_channel_mask = 0;
    out->decimator_enable_mask = 0;
    out->decimator0_source = 0;
    out->decimator1_source = 0;
    out->micbias_mask = 0;

    if (mode == NUWA_MIC_MODE_AMIC1) {
        out->slave_channel_mask = NWCD_SWR_ADC1_CH_MASK;
        out->master_dp2_channel_mask = NWCD_SWR_MASTER_DP2_MASK_MONO;
        out->decimator_enable_mask = NWCD_TX_DECIMATOR_ENABLE_MONO;
        out->decimator0_source = NWCD_TX_DECIMATOR_SRC_AMIC1;
        out->decimator1_source = 0;
        out->micbias_mask = 0x01u;
        /* Exact production AMIC1 sequence (AudioProbe.cpp NUWA_AUDIO_CS35L41 path). */
        nwcd_update(out, NWCD_REG_ANA_MICB1, NWCD_MICB_VOUT_MASK, NWCD_MICB_2P75V);
        nwcd_update(out, NWCD_REG_CDC_DIG_CLK_CTL, NWCD_TX_CLK_MASK, NWCD_TX_CLK_MASK);
        nwcd_update(out, NWCD_REG_CDC_ANA_CLK_CTL, NWCD_ANA_TX_DIV2_CLK_EN, NWCD_ANA_TX_DIV2_CLK_EN);
        nwcd_update(out, NWCD_REG_CDC_ANA_TX_CLK_CTL, NWCD_TX_SC_CLK_EN, NWCD_TX_SC_CLK_EN);
        nwcd_update(out, NWCD_REG_ANA_MICB1, NWCD_MICB_EN_MASK, NWCD_MICB_ENABLE);
        nwcd_update(out, NWCD_REG_CDC_AMIC_CTL, NWCD_AMIC1_IN_SEL, NWCD_AMIC1_IN_SEL);
        nwcd_update(out, NWCD_REG_CDC_ANA_CLK_CTL, NWCD_ANA_TX_CLK_EN | NWCD_ANA_TX_DIV2_CLK_EN,
                    NWCD_ANA_TX_CLK_EN | NWCD_ANA_TX_DIV2_CLK_EN);
        nwcd_update(out, NWCD_REG_CDC_REQ_CTL, NWCD_REQ_MASK, NWCD_REQ_FS_4P8);
        nwcd_update(out, NWCD_REG_ANA_TX_CH2, NWCD_HPF1_INIT_MASK, NWCD_HPF1_INIT_MASK);
        nwcd_update(out, NWCD_REG_CDC_TX_ANA_MODE_0_1, NWCD_TXD0_MODE_MASK, NWCD_TX_ANA_MODE_NORMAL);
        nwcd_update(out, NWCD_REG_CDC_DIG_CLK_CTL, NWCD_TXD0_CLK_EN, NWCD_TXD0_CLK_EN);
        nwcd_update(out, NWCD_REG_ANA_TX_CH2, NWCD_HPF1_INIT_MASK, 0u);
        nwcd_update(out, NWCD_REG_ANA_TX_CH1, NWCD_ADC_GAIN_MASK, NWCD_ADC1_GAIN);
        return 1;
    }

    out->slave_channel_mask = mode == NUWA_MIC_MODE_AMIC5 ? NWCD_SWR_AMIC5_CH_MASK : 0x03u;
    out->master_dp2_channel_mask = mode == NUWA_MIC_MODE_AMIC5 ? 0x02u : NWCD_SWR_MASTER_DP2_MASK_DUAL;
    out->decimator_enable_mask = mode == NUWA_MIC_MODE_AMIC5 ? NWCD_TX_DECIMATOR_ENABLE_MONO
                                                              : NWCD_TX_DECIMATOR_ENABLE_DUAL;
    out->decimator0_source = mode == NUWA_MIC_MODE_AMIC5 ? NWCD_TX_DECIMATOR_SRC_AMIC5
                                                         : NWCD_TX_DECIMATOR_SRC_AMIC1;
    out->decimator1_source = mode == NUWA_MIC_MODE_DUAL ? NWCD_TX_DECIMATOR_SRC_AMIC5 : 0u;
    out->micbias_mask = mode == NUWA_MIC_MODE_AMIC5 ? 0x08u : 0x09u;

    /* Shared TX clocks and request control. */
    nwcd_update(out, NWCD_REG_CDC_DIG_CLK_CTL, NWCD_TX_CLK_MASK, NWCD_TX_CLK_MASK);
    nwcd_update(out, NWCD_REG_CDC_ANA_CLK_CTL, NWCD_ANA_TX_DIV2_CLK_EN, NWCD_ANA_TX_DIV2_CLK_EN);
    nwcd_update(out, NWCD_REG_CDC_ANA_TX_CLK_CTL, NWCD_TX_SC_CLK_EN, NWCD_TX_SC_CLK_EN);

    if (mode == NUWA_MIC_MODE_DUAL) {
        nwcd_update(out, NWCD_REG_ANA_MICB1, NWCD_MICB_VOUT_MASK, NWCD_MICB_2P75V);
    }
    nwcd_update(out, NWCD_REG_ANA_MICB4, NWCD_MICB_VOUT_MASK, NWCD_MICB_2P75V);
    if (mode == NUWA_MIC_MODE_DUAL) {
        nwcd_update(out, NWCD_REG_ANA_MICB1, NWCD_MICB_EN_MASK, NWCD_MICB_ENABLE);
    }
    nwcd_update(out, NWCD_REG_ANA_MICB4, NWCD_MICB_EN_MASK, NWCD_MICB_ENABLE);
    nwcd_update(out, NWCD_REG_CDC_AMIC_CTL, NWCD_AMIC1_IN_SEL | NWCD_AMIC5_IN_SEL,
                mode == NUWA_MIC_MODE_DUAL ? (NWCD_AMIC1_IN_SEL | NWCD_AMIC5_IN_SEL) : NWCD_AMIC5_IN_SEL);
    nwcd_update(out, NWCD_REG_CDC_ANA_CLK_CTL, NWCD_ANA_TX_CLK_EN | NWCD_ANA_TX_DIV2_CLK_EN,
                NWCD_ANA_TX_CLK_EN | NWCD_ANA_TX_DIV2_CLK_EN);
    nwcd_update(out, NWCD_REG_CDC_REQ_CTL, NWCD_REQ_MASK, NWCD_REQ_FS_4P8);

    if (mode == NUWA_MIC_MODE_DUAL) {
        nwcd_update(out, NWCD_REG_ANA_TX_CH2, NWCD_HPF1_INIT_MASK, NWCD_HPF1_INIT_MASK);
        nwcd_update(out, NWCD_REG_CDC_TX_ANA_MODE_0_1, NWCD_TXD0_MODE_MASK, NWCD_TX_ANA_MODE_NORMAL);
        nwcd_update(out, NWCD_REG_CDC_DIG_CLK_CTL, NWCD_TXD0_CLK_EN, NWCD_TXD0_CLK_EN);
        nwcd_update(out, NWCD_REG_ANA_TX_CH2, NWCD_HPF1_INIT_MASK, 0u);
        nwcd_update(out, NWCD_REG_ANA_TX_CH1, NWCD_ADC_GAIN_MASK, NWCD_ADC1_GAIN);
    }

    nwcd_update(out, NWCD_REG_ANA_TX_CH4, NWCD_HPF4_INIT_MASK, NWCD_HPF4_INIT_MASK);
    nwcd_update(out, NWCD_REG_CDC_TX_ANA_MODE_2_3, NWCD_TXD3_MODE_MASK, NWCD_TX_ANA_MODE_NORMAL << 4);
    nwcd_update(out, NWCD_REG_CDC_DIG_CLK_CTL, NWCD_TXD3_CLK_EN, NWCD_TXD3_CLK_EN);
    nwcd_update(out, NWCD_REG_ANA_TX_CH4, NWCD_HPF4_INIT_MASK, 0u);
    nwcd_update(out, NWCD_REG_ANA_TX_CH4, NWCD_ADC_GAIN_MASK, NWCD_ADC4_GAIN);
    return 1;
}

#ifdef __cplusplus
}
#endif
#endif
