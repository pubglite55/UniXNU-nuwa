/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomCamPipeline.h"

typedef struct {
    uint32_t tlmm_ctl[256];
    uint32_t tlmm_io[256];
    uint32_t cci_st[2];
    uint32_t cci_rx_lvl[2];
    uint32_t cci_q_cnt[2][2][2];
    uint32_t csid_top_st[2];
    uint32_t csid_bd_st[2];
    uint32_t csid_rdi_st[2];
    uint32_t vfe_addr[2];
    uint32_t vfe_updates[2];
    uint32_t smmu_scr0;
    uint32_t gcc_ahb_val;
    uint32_t last_master[2];
    uint32_t last_slave[2];
} FakePlat;

static uint32_t fp_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakePlat *p = (FakePlat *)ctx;
    if (region == QCOM_CAM_REG_APPS_RSC) {
        if (off == 0U) return 0x00030000U;
        if (off == 0x0D00U + 672U + 0x28U) return 1U;
        if (off == 0x0D00U + 0x04U) return 2U;
        return 0U;
    }
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_AHB_CBCR) return p->gcc_ahb_val ? p->gcc_ahb_val : 0x80000002U;
        if (off == SM8550_GCC_CAM_BCR) return 0U;
        return 0x00000001U;
    } else if (region == QCOM_CAM_REG_TLMM) {
        uint32_t g = off / 0x1000U;
        uint32_t v = (g < 256U) ? p->tlmm_ctl[g] : 0U;
        if (g == 104U || g == 208U || g == 209U) v |= (1U << 11);
        return v;
    }
    if (region == QCOM_CAM_REG_CAMCC) {
        if (off == CAMCC_TITAN_TOP_GDSCR + 4U) return (1U << 16);
        if (off == CAMCC_PLL0_BASE + CAMCC_PLL_MODE) return (1U << 31) | 5U;
        if (off == CAMCC_PLL2_BASE + CAMCC_PLL_MODE) return (1U << 31) | 7U;
        return 1U;
    }
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_BCR) return 0U;
        if (off == SM8550_GCC_CAM_AHB_CBCR) return p->gcc_ahb_val ? p->gcc_ahb_val : 0x80000002U;
        return 0x00000001U;
    }
    if (region == QCOM_CAM_REG_CCI0 || region == QCOM_CAM_REG_CCI1) {
        uint32_t i = (region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
        if (off == CCI2_HW_VERSION) return 0x01020000U;
        if (off == CCI2_IRQ_STATUS_0) return p->cci_st[i];
        for (uint32_t m = 0U; m < 2U; m++) {
            if (off == CCI2_READ_BUF_LEVEL(m)) return p->cci_rx_lvl[i];
            if (off == CCI2_READ_DATA(m)) {
                p->cci_rx_lvl[i] = 0U;
                if (i == 0U) return 0x00E13800U; /* dummy + S5KJN1 0x38, 0xE1 */
                return (p->last_slave[i] == 0x3CU) ? 0x002B0000U : 0x44325600U; /* OV02B1B / OV32D40 */
            }
            for (uint32_t q = 0U; q < 2U; q++) {
                if (off == CCI2_Q_CUR_WORD_CNT(m, q)) return p->cci_q_cnt[i][m][q];
            }
        }
        return 0U;
    }
    if (region == QCOM_CAM_REG_CSID_LITE0 || region == QCOM_CAM_REG_CSID_LITE1) {
        uint32_t i = (region == QCOM_CAM_REG_CSID_LITE1) ? 1U : 0U;
        if (off == CSID780_HW_VERSION) return 0x07080000U;
        if (off == CSID780_TOP_IRQ_STATUS) return p->csid_top_st[i];
        if (off == CSID780_BUF_DONE_IRQ_STATUS) return p->csid_bd_st[i];
        if (off == CSID780_RDI_IRQ_STATUS(0U)) return p->csid_rdi_st[i];
        return 0U;
    }
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off == 0x000U) return p->smmu_scr0; /* global bypass */
    }
    return 0U;
}

static void fp_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakePlat *p = (FakePlat *)ctx;
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_AHB_CBCR) p->gcc_ahb_val = val & ~0x80000000U;
    } else if (region == QCOM_CAM_REG_TLMM) {
        uint32_t g = off / 0x1000U;
        uint32_t sub = off & 0xFFFU;
        if (g < 256U) {
            if (sub == 0U) p->tlmm_ctl[g] = val;
            else if (sub == 4U) p->tlmm_io[g] = val;
        }
    } else if (region == QCOM_CAM_REG_CCI0 || region == QCOM_CAM_REG_CCI1) {
        uint32_t i = (region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
        if (off == CCI2_RESET_CMD) {
            p->cci_st[i] = CCI2_IRQ_RST_DONE_ACK;
            memset(p->cci_q_cnt[i], 0, sizeof(p->cci_q_cnt[i]));
        } else if (off == CCI2_IRQ_CLEAR_0) {
            p->cci_st[i] &= ~val;
        } else if (off == CCI2_HALT_REQ) {
            p->cci_st[i] |= CCI2_IRQ_M0_HALT_ACK | CCI2_IRQ_M1_HALT_ACK;
        } else if (off == CCI2_QUEUE_START) {
            for (uint32_t m = 0U; m < 2U; m++) {
                if (val & (1U << (m * 2U))) {
                    p->cci_q_cnt[i][m][0] = 0U;
                    p->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_REPORT : CCI2_IRQ_M1_Q0_REPORT;
                }
                if (val & (1U << (m * 2U + 1U))) {
                    p->cci_q_cnt[i][m][1] = 0U;
                    p->cci_rx_lvl[i] = 1U;
                    p->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_RD_DONE : CCI2_IRQ_M1_RD_DONE;
                }
            }
        } else {
            for (uint32_t m = 0U; m < 2U; m++) {
                for (uint32_t q = 0U; q < 2U; q++) {
                    if (off == CCI2_Q_LOAD_DATA(m, q)) {
                        if (p->cci_q_cnt[i][m][q] == 0U && (val & 0xFU) == CCI2_OP_SET_PARAM) {
                            p->last_master[i] = m;
                            p->last_slave[i] = (val >> 4) & 0x7FU;
                        }
                        p->cci_q_cnt[i][m][q]++;
                    }
                }
            }
        }
    } else if (region == QCOM_CAM_REG_CSID_LITE0 || region == QCOM_CAM_REG_CSID_LITE1) {
        uint32_t i = (region == QCOM_CAM_REG_CSID_LITE1) ? 1U : 0U;
        if (off == CSID780_RST_CMD) p->csid_top_st[i] = CSID780_TOP_IRQ_RESET_DONE;
        if (off == CSID780_TOP_IRQ_CLEAR) p->csid_top_st[i] &= ~val;
        if (off == CSID780_BUF_DONE_IRQ_CLEAR) p->csid_bd_st[i] &= ~val;
        if (off == CSID780_RDI_IRQ_CLEAR(0U)) p->csid_rdi_st[i] &= ~val;
    } else if (region == QCOM_CAM_REG_VFE_LITE0 || region == QCOM_CAM_REG_VFE_LITE1) {
        uint32_t i = (region == QCOM_CAM_REG_VFE_LITE1) ? 1U : 0U;
        if (off == VFE780_BUS_WM_IMAGE_ADDR(0U)) {
            p->vfe_addr[i] = val;
            p->vfe_updates[i]++;
        }
    }
}

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { put_le16(p, (uint16_t)v); put_le16(p + 2, (uint16_t)(v >> 16)); }

static void build_db(uint8_t *db, uint32_t sz)
{
    memset(db, 0, sz);
    put_le32(db + 4U, 0x0C0330DBU);
    const char *names[] = {
        "xo.lvl", "mxc.lvl", "mmcx.lvl",
        "bobb2", "smpg4", "smpg6", "ldoe1", "ldoe3",
        "ldob4", "ldom2", "ldom4", "ldom5", "ldom1", "ldom3",
        "CN0", "MM0", "MM1",
    };
    const uint32_t n = (uint32_t)(sizeof(names) / sizeof(names[0]));
    put_le16(db + 8U, 1U);
    put_le16(db + 10U, 0U);
    put_le16(db + 12U, 0x400U);
    put_le16(db + 14U, (uint16_t)n);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *ent = db + 144U + 24U * i;
        memcpy(ent, names[i], strlen(names[i]));
        put_le32(ent + 16U, 0x30000U + 0x100U * i);
        if (i < 3U) {
            put_le16(ent + 20U, 6U);
            put_le16(ent + 22U, (uint16_t)(8U * i));
            uint8_t *d = db + 144U + 0x400U + 8U * i;
            put_le16(d + 0U, 0x40U);
            put_le16(d + 2U, 0x80U);
            put_le16(d + 4U, 256U);
        }
    }
}

int main(void)
{
    assert(qcom_cam_board_select(QCOM_CAM_BOARD_SHENG) == 0);
    uint8_t db[4096];
    build_db(db, sizeof(db));

    FakePlat plat;
    memset(&plat, 0, sizeof(plat));
    plat.smmu_scr0 = 1U; /* ARM SMMUv2 SCR0.CLIENTPD=1 -> global bypass */
    const QcomCamOps ops = { &plat, fp_rd, fp_wr, NULL, NULL, NULL, NULL, NULL, NULL };

    QcomCamPipeline pipe;
    qcom_cam_pipeline_init(&pipe, &ops);
    assert(qcom_cam_pipeline_bringup(&pipe, db, sizeof(db), 1U) == 0);
    assert(pipe.powered_up == 1U && pipe.sensors_awake == 1U);
    assert(pipe.cci0_ver == 0x01020000U && pipe.cci1_ver == 0x01020000U);
    assert(pipe.cci0_rst_ok == 1U && pipe.cci1_rst_ok == 1U);
    assert(pipe.streams[0].probed == 1U && pipe.streams[0].chip_id == 0x38E1U);
    assert(pipe.streams[1].probed == 1U && pipe.streams[1].chip_id == 0x563244U);
    assert(pipe.depth_probed == 1U && pipe.depth_chip_id == 0x002BU);

    /* Allocate small backing buffers sized to S5KJN1_RAW_BYTES (shared ping-pong pool) */
    const uint32_t dma_sz = (S5KJN1_RAW_BYTES + 16383U) & ~16383U;
    uint8_t *buf0 = (uint8_t *)calloc(1, dma_sz);
    uint8_t *buf1 = (uint8_t *)calloc(1, dma_sz);
    assert(buf0 && buf1);
    const uint64_t pa0 = 0x0000000200000000ULL;
    const uint64_t pa1 = 0x0000000201000000ULL;

    /* Early start failures must release any shared DMA owner (defensive paths). */
    QcomCamPipeline early;
    qcom_cam_pipeline_init(&early, &ops);
    assert(early.powered_up == 0U);
    assert(qcom_cam_pipeline_attach_dma(&early, 0U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(early.shared_dma_owner == 1U);
    assert(qcom_cam_pipeline_start(&early, 0U) == QCOM_CAM_START_ERR_ARGS);
    assert(early.shared_dma_owner == 0U && early.streams[0].dma_shared == 0U &&
           early.streams[0].dma_pa[0] == 0ULL && early.streams[0].dma_va[0] == NULL);

    /* NO_DESC early failure releases a stale owner */
    qcom_cam_pipeline_init(&early, &ops);
    early.powered_up = 1U;
    early.streams[0].sensor_id = (QcomCamSensorId)99;
    early.streams[0].dma_shared = 1U;
    early.shared_dma_owner = 1U;
    assert(qcom_cam_pipeline_start(&early, 0U) == QCOM_CAM_START_ERR_NO_DESC);
    assert(early.shared_dma_owner == 0U && early.streams[0].dma_shared == 0U);

    /* DMA early failure releases owner */
    qcom_cam_pipeline_init(&early, &ops);
    early.powered_up = 1U;
    early.streams[0].dma_shared = 1U;
    early.shared_dma_owner = 1U;
    assert(qcom_cam_pipeline_start(&early, 0U) == QCOM_CAM_START_ERR_DMA);
    assert(early.shared_dma_owner == 0U && early.streams[0].dma_shared == 0U);

    /* Reject unaligned / >40-bit / undersized DMA */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 0U, buf0, pa0 | 0x10ULL, buf1, pa1, dma_sz, 1) == -3);
    assert(qcom_cam_pipeline_attach_dma(&pipe, 0U, buf0, 0x0000020000000000ULL, buf1, pa1, dma_sz, 1) == -3);
    assert(qcom_cam_pipeline_attach_dma(&pipe, 0U, buf0, pa0, buf1, pa1, 4096U, 1) == -2);

    /* Shared DMA exclusivity */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 0U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_attach_dma(&pipe, 1U, buf0, pa0, buf1, pa1, dma_sz, 1) == -4);

    /* Safe idle & auto-wake on start */
    qcom_cam_pipeline_idle(&pipe);
    assert(pipe.sensors_awake == 0U);
    assert(plat.tlmm_io[SHENG_CAM_GPIO_RST_REAR] == 0U);
    assert(qcom_cam_pipeline_start(&pipe, 0U) == 0);
    assert(pipe.sensors_awake == 1U);
    assert(plat.tlmm_io[SHENG_CAM_GPIO_RST_REAR] == 2U);
    assert(pipe.smmu_cb == QCOM_CAM_SMMU_GLOBAL_BYPASS);
    assert(pipe.streams[0].streaming == 1);
    assert(plat.vfe_addr[0] == (uint32_t)(pa0 >> 8));

    /* Copy before any frame ready must fail */
    uint8_t nv12[64U * 48U * 3U / 2U];
    uint8_t yuy2[64U * 48U * 2U];
    uint32_t rb = 0xFFFFFFFFU;
    assert(qcom_cam_pipeline_ready_buf(&pipe, 0U, &rb) == -2);
    assert(qcom_cam_pipeline_copy_nv12(&pipe, 0U, nv12, 64U, 48U) == -2);

    /* Fire 2 frame-done IRQs on CSID_LITE0 -> ping-pong swaps pa0 -> pa1 -> pa0 */
    int ready = 0;
    plat.csid_bd_st[0] = CSID780_LITE_BUF_DONE_RDI(0U);
    assert(qcom_cam_pipeline_isr(&pipe, 0U, &ready) == 1 && ready == 1);
    assert(pipe.streams[0].hw_frames == 1U && pipe.streams[0].ready_buf == 0U && pipe.streams[0].active_buf == 1U);
    assert(plat.vfe_addr[0] == (uint32_t)(pa1 >> 8));
    assert(qcom_cam_pipeline_ready_buf(&pipe, 0U, &rb) == 0 && rb == 0U);

    plat.csid_bd_st[0] = CSID780_LITE_BUF_DONE_RDI(0U);
    assert(qcom_cam_pipeline_isr(&pipe, 0U, &ready) == 1 && ready == 1);
    assert(pipe.streams[0].hw_frames == 2U && pipe.streams[0].ready_buf == 1U && pipe.streams[0].active_buf == 0U);
    assert(plat.vfe_addr[0] == (uint32_t)(pa0 >> 8));
    assert(qcom_cam_pipeline_ready_buf(&pipe, 0U, &rb) == 0 && rb == 1U);

    /* Spurious IRQ ignored */
    assert(qcom_cam_pipeline_isr(&pipe, 0U, &ready) == 0 && ready == 0);

    /* Fill completed buffer 1 with solid gray RAW10 -> copy_nv12 succeeds */
    for (uint32_t y = 0U; y < S5KJN1_RAW_HEIGHT; y++) {
        uint8_t *row = buf1 + (size_t)y * S5KJN1_RAW_STRIDE;
        for (uint32_t x = 0U; x < S5KJN1_RAW_WIDTH; x += 4U) {
            qcom_cam_raw10_pack4(row + (x >> 2) * 5U, 300U, 300U, 300U, 300U);
        }
    }
    assert(qcom_cam_pipeline_copy_nv12(&pipe, 0U, nv12, 64U, 48U) == 0);
    assert(nv12[64U * 48U] >= 126U && nv12[64U * 48U] <= 130U);
    /* Explicit snapshotted-buffer variant matches the ready buffer and rejects idx>1 */
    assert(qcom_cam_pipeline_copy_nv12_idx(&pipe, 0U, 1U, nv12, 64U, 48U) == 0);
    assert(qcom_cam_pipeline_copy_nv12_idx(&pipe, 0U, 2U, nv12, 64U, 48U) == -1);
    assert(qcom_cam_pipeline_copy_yuy2_idx(&pipe, 0U, 1U, yuy2, 64U, 48U) == 0);

    /* Stop rear releases shared DMA so front can acquire it */
    qcom_cam_pipeline_stop(&pipe, 0U);
    assert(pipe.shared_dma_owner == 0U && pipe.streams[0].streaming == 0);
    assert(qcom_cam_pipeline_attach_dma(&pipe, 1U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_start(&pipe, 1U) == 0);
    assert(pipe.streams[1].streaming == 1 && pipe.shared_dma_owner == 2U);

    plat.csid_bd_st[1] = CSID780_LITE_BUF_DONE_RDI(0U);
    assert(qcom_cam_pipeline_isr(&pipe, 1U, &ready) == 1 && ready == 1);
    assert(pipe.streams[1].hw_frames == 1U);
    qcom_cam_pipeline_idle(&pipe);
    assert(pipe.streams[1].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);

    free(buf0);
    free(buf1);
    printf("PASS cam_pipeline_host\n");
    return 0;
}
