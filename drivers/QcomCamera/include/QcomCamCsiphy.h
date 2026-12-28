/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamCsiphy.h - Qualcomm SM8550 CSIPHY 3PH Gen2 (1.0) receiver driver.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-csiphy-3ph-1-0.c.
 */
#ifndef QCOM_CAM_CSIPHY_H
#define QCOM_CAM_CSIPHY_H

#include "QcomCamHw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CSIPHY_SM8550_CMN_OFF         0x1000U
#define CSIPHY_SM8550_CMN_CTRL(n)     (CSIPHY_SM8550_CMN_OFF + 4U * (n))
#define CSIPHY_SM8550_DEFAULT_TIMER   400000000ULL /* 400 MHz CSIxPHYTIMER */
#define CSIPHY_SM8550_DEFAULT_SETTLE  0x1DU        /* 850 MHz link_freq @ 400 MHz timer */

typedef enum QcomCamCsiphyParamType {
    CSIPHY_PARAM_DEFAULT           = 0,
    CSIPHY_PARAM_SETTLE_CNT_LOWER  = 1,
    CSIPHY_PARAM_SETTLE_CNT_HIGHER = 2,
} QcomCamCsiphyParamType;

typedef struct QcomCamCsiphyReg {
    uint16_t addr;
    uint8_t  val;
    uint8_t  delay_us;
    uint8_t  type;
} QcomCamCsiphyReg;

/* Exact Linux csiphy_settle_cnt_calc(link_freq_hz, timer_clk_hz) */
uint8_t qcom_cam_csiphy_settle_cnt(uint64_t link_freq_hz, uint64_t timer_clk_hz);

/* Compute CSIPHY_3PH_CMN_CSI_COMMON_CTRL5 lane + clock enable mask */
uint8_t qcom_cam_csiphy_lane_mask(uint8_t lane_cnt, const uint8_t *lane_pos);

/* Enable/disable CSIPHY 3PH Gen2 using the 100-entry SM8550 lane register table */
void qcom_cam_csiphy_enable(const QcomCamOps *ops, uint32_t region,
                            uint8_t lane_cnt, const uint8_t *lane_pos,
                            uint64_t link_freq_hz, uint64_t timer_clk_hz);
void qcom_cam_csiphy_disable(const QcomCamOps *ops, uint32_t region);
/* Only the verified nuwa mode-2 lane layouts are supported. Reject an
 * unsupported layout/rate before the first MMIO write. */
int qcom_cam_csiphy_enable_nuwa(const QcomCamOps *ops, uint32_t region,
                                uint8_t lanes, const uint8_t *positions,
                                uint8_t cphy, uint64_t rate_hz, uint8_t settle);

/* Expose table for verification tests */
const QcomCamCsiphyReg *qcom_cam_csiphy_sm8550_regs(uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_CSIPHY_H */
