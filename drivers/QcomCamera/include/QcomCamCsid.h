/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamCsid.h - Qualcomm SM8550 Titan 780 CSID_LITE (Gen3) CSI-2 decoder.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-csid-gen3.c.
 */
#ifndef QCOM_CAM_CSID_H
#define QCOM_CAM_CSID_H

#include "QcomCamHw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CSID780_HW_VERSION            0x0000U
#define CSID780_RST_CFG               0x000CU
#define CSID780_RST_MODE              (1U << 0)
#define CSID780_RST_LOCATION          (1U << 4)
#define CSID780_RST_CMD               0x0010U
#define CSID780_SELECT_HW_RST         (1U << 0)
#define CSID780_SELECT_IRQ_RST        (1U << 2)
#define CSID780_IRQ_CMD               0x0014U
#define CSID780_IRQ_CMD_CLEAR         (1U << 0)
#define CSID780_RUP_AUP_CMD           0x0018U
#define CSID780_RUP_AUP_RDI(rdi)      ((1U << 4 | 1U << 20) << (rdi))

#define CSID780_TOP_IRQ_STATUS        0x007CU
#define CSID780_TOP_IRQ_RESET_DONE    (1U << 0)
#define CSID780_TOP_IRQ_MASK          0x0080U
#define CSID780_TOP_IRQ_CLEAR         0x0084U

#define CSID780_BUF_DONE_IRQ_STATUS   0x008CU
#define CSID780_BUF_DONE_IRQ_MASK     0x0090U
#define CSID780_BUF_DONE_IRQ_CLEAR    0x0094U
#define CSID780_LITE_BUF_DONE_RDI(i)  (1U << (1U + (i)))

#define CSID780_RX_IRQ_STATUS         0x009CU
#define CSID780_RX_IRQ_MASK           0x00A0U
#define CSID780_RX_IRQ_CLEAR          0x00A4U

#define CSID780_RDI_IRQ_STATUS(i)     (0x00ECU + 0x10U * (i))
#define CSID780_RDI_IRQ_MASK(i)       (0x00F0U + 0x10U * (i))
#define CSID780_RDI_IRQ_CLEAR(i)      (0x00F4U + 0x10U * (i))
#define CSID780_RDI_IRQ_RUP_DONE      (1U << 23)

#define CSID780_RX_CFG0               0x0200U
#define CSID780_RX_CFG1               0x0204U
#define CSID780_RX_CFG1_ECC_EN        (1U << 0)
#define CSID780_RX_CFG1_VC_MODE       (1U << 2)

#define CSID780_RDI_CFG0(i)           (0x0500U + 0x100U * (i))
#define CSID780_RDI_CTRL(i)           (0x0504U + 0x100U * (i))
#define CSID780_RDI_CFG1(i)           (0x0510U + 0x100U * (i))
#define CSID780_RDI_IRQ_SUB_PAT(i)    (0x0548U + 0x100U * (i))
#define CSID780_RDI_IRQ_SUB_PER(i)    (0x054CU + 0x100U * (i))

#define CSID780_RDI_CFG0_TS_EN        (1U << 6)
#define CSID780_RDI_CFG0_TS_STB_SEL   (1U << 8)
#define CSID780_RDI_CFG0_EN           (1U << 31)
#define CSID780_RDI_CTRL_START        (1U << 0)

#define CSID780_DECODE_PAYLOAD_ONLY   0xFU
#define CSID780_DT_RAW10              0x2BU
#define CSID780_PHY_SEL_BASE_IDX      1U

typedef struct QcomCamCsidConfig {
    uint8_t  csiphy_id;
    uint8_t  lane_cnt;
    uint16_t lane_assign; /* default 0x3210 */
    uint8_t  rdi;         /* default 0 */
    uint8_t  vc;          /* virtual channel 0..31 */
    uint8_t  data_type;   /* e.g. CSID780_DT_RAW10 (0x2B) */
    uint8_t  phy_type;    /* 0 D-PHY; 1 C-PHY (RX_CFG0[25:24]) */
} QcomCamCsidConfig;

typedef struct QcomCamCsidIrqEvent {
    uint32_t top_status;
    uint32_t rx_status;
    uint32_t buf_done_status;
    uint32_t rdi_status;
    int      reset_done;
    int      rup_done;
    int      buf_done;
    int      handled;
} QcomCamCsidIrqEvent;

int      qcom_cam_csid_reset(const QcomCamOps *ops, uint32_t region, uint8_t rdi,
                             volatile int32_t *external_rst_done, uint32_t *out_version);
void     qcom_cam_csid_configure_stream(const QcomCamOps *ops, uint32_t region,
                                        const QcomCamCsidConfig *cfg, int enable);
void     qcom_cam_csid_stop(const QcomCamOps *ops, uint32_t region, uint8_t rdi);
void     qcom_cam_csid_rup_aup(const QcomCamOps *ops, uint32_t region, uint8_t rdi);
int      qcom_cam_csid_handle_irq(const QcomCamOps *ops, uint32_t region, uint8_t rdi,
                                  QcomCamCsidIrqEvent *ev);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_CSID_H */
