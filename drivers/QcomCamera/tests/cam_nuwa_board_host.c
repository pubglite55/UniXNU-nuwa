/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * cam_nuwa_board_host.c - Fake-MMIO policy test for the Xiaomi 13 Pro (nuwa)
 * SM8550 camera board profile: 4 sensors (IMX989 wide / OV32C front / 2x S5KJN1
 * tele+ultra), RPMh rail + BCM votes, CAMCC MCLK/CSIPHY clocks, TLMM pinmux,
 * per-sensor power gating, CCI probing, pipeline start/stop and mode-2 streaming.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "QcomCamPipeline.h"

typedef struct {
    uint32_t tlmm_ctl[256];
    uint32_t tlmm_io[256];
    uint32_t camcc[0x20000 / 4];
    uint32_t gcc_ahb_val;
    uint32_t rpmh_tx_cnt;
    uint32_t rsc_irqen_writes;
    uint32_t rsc_lock_cnt;
    uint32_t rsc_unlock_cnt;
    uint32_t rpmh_log[256][2];
    uint32_t rpmh_log_cnt;
    uint32_t cci_st[2];
    uint32_t cci_rx_lvl[2];
    uint32_t cci_q_cnt[2][2][2];
    uint32_t cci_last_slave[2];
    uint32_t cci_last_master[2];
    uint32_t cci_wr_cnt[2];
    uint32_t gateway_writes;
    uint32_t csid_top_st[2];
    uint32_t csid_bd_st[2];
    uint32_t csid_rdi_st[2];
    uint32_t vfe_addr[2];
    uint32_t vfe_updates[2];
    uint32_t vfe_cfg[2];
    uint32_t csiphy_ctrl5[QCOM_CAM_REG_COUNT];
    uint32_t csiphy_ctrl6[QCOM_CAM_REG_COUNT];
    uint32_t sleep_us;
    uint32_t mclk_cbcr_last[5];
    uint8_t  bad_id;
    uint32_t cci_id_override[2][2]; /* [cci][master] nonzero -> raw CCI2_READ_DATA word */
    uint32_t cci_nack_countdown;    /* 0=off; decremented per write queue start; 0 -> one NACK */
    uint32_t cci_nack_done;
    uint32_t cci_reset_timeout;     /* 1 -> CCI2_RESET_CMD never acks RST_DONE */
    uint32_t csid_reset_timeout;    /* 1 -> CSID780_RST_CMD never sets RESET_DONE */
    const volatile int32_t *watch_streaming; /* if set, count cleanup writes seen while != 0 */
    uint32_t streaming_seen_in_cleanup;
} FakeNuwa;

static uint32_t gSmmu[0x100000U / 4U];

static int is_csiphy_region(uint32_t region)
{
    return region == QCOM_CAM_REG_CSIPHY2 || region == QCOM_CAM_REG_CSIPHY3 ||
           region == QCOM_CAM_REG_CSIPHY4 || region == QCOM_CAM_REG_CSIPHY5;
}

static uint32_t nv_camcc_rd(FakeNuwa *h, uint32_t off)
{
    if (off == CAMCC_TITAN_TOP_GDSCR + 4U) return (1U << 16);
    if (off == CAMCC_PLL0_BASE + CAMCC_PLL_MODE) return (1U << 31) | 5U;
    if (off == CAMCC_PLL2_BASE + CAMCC_PLL_MODE) return (1U << 31) | 7U;
    return h->camcc[off / 4U];
}

static uint32_t nv_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakeNuwa *h = (FakeNuwa *)ctx;
    if (region == QCOM_CAM_REG_APPS_RSC) {
        if (off == 0U) return 0x00030000U;
        if (off == 0x0D00U + 672U * 2U + 0x28U) return 1U;
        if (off == 0x0D00U + 672U * 2U + 0x40U) return (1U << 16);
        return 0U;
    }
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_BCR) return 0U;
        if (off == SM8550_GCC_CAM_AHB_CBCR) return h->gcc_ahb_val ? h->gcc_ahb_val : 0x80000002U;
        return 0x00000001U;
    }
    if (region == QCOM_CAM_REG_TLMM) {
        const uint32_t gpio = off / 0x1000U;
        const uint32_t sub  = off & 0xFFFU;
        if (sub != 0U) return 0U;
        if (gpio == 104U || gpio == 208U || gpio == 209U) return h->tlmm_ctl[gpio] | (1U << 11);
        return (gpio < 256U) ? h->tlmm_ctl[gpio] : 0U;
    }
    if (region == QCOM_CAM_REG_CAMCC) return nv_camcc_rd(h, off);
    if (region == QCOM_CAM_REG_CCI0 || region == QCOM_CAM_REG_CCI1) {
        const uint32_t i = (region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
        if (off == CCI2_HW_VERSION) return 0x01020000U;
        if (off == CCI2_IRQ_STATUS_0) return h->cci_st[i];
        for (uint32_t m = 0U; m < 2U; m++) {
            if (off == CCI2_READ_BUF_LEVEL(m)) return h->cci_rx_lvl[i];
            if (off == CCI2_READ_DATA(m)) {
                h->cci_rx_lvl[i] = 0U;
                if (h->bad_id) return 0U;
                if (h->cci_id_override[i][m & 1U] != 0U) return h->cci_id_override[i][m & 1U];
                if (i == 0U) {
                    /* CCI0 M1 = wide IMX989 (0x0989), M0 = tele S5KJN1 (0x38E1) */
                    return (h->cci_last_master[i] == 1U) ? 0x00890900U : 0x00E13800U;
                }
                /* CCI1 M1 = front OV32C (0x563243), M0 = ultra S5KJN1 (0x38E1) */
                return (h->cci_last_master[i] == 1U) ? 0x43325600U : 0x00E13800U;
            }
            for (uint32_t q = 0U; q < 2U; q++) {
                if (off == CCI2_Q_CUR_WORD_CNT(m, q)) return h->cci_q_cnt[i][m][q];
            }
        }
        return 0U;
    }
    if (region == QCOM_CAM_REG_CSID_LITE0 || region == QCOM_CAM_REG_CSID_LITE1) {
        const uint32_t i = (region == QCOM_CAM_REG_CSID_LITE1) ? 1U : 0U;
        if (off == CSID780_HW_VERSION) return 0x07080000U;
        if (off == CSID780_TOP_IRQ_STATUS) return h->csid_top_st[i];
        if (off == CSID780_BUF_DONE_IRQ_STATUS) return h->csid_bd_st[i];
        if (off == CSID780_RDI_IRQ_STATUS(0U)) return h->csid_rdi_st[i];
        return 0U;
    }
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off + 4U <= sizeof(gSmmu)) return gSmmu[off / 4U];
    }
    return 0U;
}

static void nv_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakeNuwa *h = (FakeNuwa *)ctx;
    if (h->watch_streaming) {
        /* Cleanup-only markers: VFE WM disable and CSIPHY disable (CTRL5=0). */
        const int vfe_stop = (region == QCOM_CAM_REG_VFE_LITE0 || region == QCOM_CAM_REG_VFE_LITE1) &&
                             off == VFE780_BUS_WM_CFG(0U) && val == 0U;
        const int csiphy_off = is_csiphy_region(region) &&
                               off == CSIPHY_SM8550_CMN_CTRL(5U) && val == 0U;
        if ((vfe_stop || csiphy_off) &&
            __atomic_load_n(h->watch_streaming, __ATOMIC_ACQUIRE) != 0) {
            h->streaming_seen_in_cleanup++;
        }
    }
    if (region == QCOM_CAM_REG_APPS_RSC) {
        if (off == 0x0D00U) h->rsc_irqen_writes++;
        if (off == 0x0D00U + 672U * 2U + 0x38U && h->rpmh_log_cnt < 256U) {
            h->rpmh_log[h->rpmh_log_cnt][0] = val;
        }
        if (off == 0x0D00U + 672U * 2U + 0x3CU) {
            if (h->rpmh_log_cnt < 256U) {
                h->rpmh_log[h->rpmh_log_cnt][1] = val;
                h->rpmh_log_cnt++;
            }
            h->rpmh_tx_cnt++;
        }
        return;
    }
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_AHB_CBCR) h->gcc_ahb_val = val & ~0x80000000U;
        return;
    }
    if (region == QCOM_CAM_REG_TLMM) {
        const uint32_t gpio = off / 0x1000U;
        const uint32_t sub  = off & 0xFFFU;
        if (gpio < 256U) {
            if (sub == 0U) h->tlmm_ctl[gpio] = val;
            else if (sub == 4U) h->tlmm_io[gpio] = val;
        }
        return;
    }
    if (region == QCOM_CAM_REG_CAMCC) {
        uint32_t v = val;
        /* RCG2 UPDATE (bit 0) self-clears once the new config is latched. */
        if ((off & 0xFFFU) == 0U && off != CAMCC_PLL0_BASE && off != CAMCC_PLL2_BASE && (val & 1U)) {
            v = val & ~1U;
        }
        h->camcc[off / 4U] = v;
        if (off == CAMCC_MCLK1_CBCR) h->mclk_cbcr_last[1] = v;
        else if (off == CAMCC_MCLK2_CBCR) h->mclk_cbcr_last[2] = v;
        else if (off == CAMCC_MCLK3_CBCR) h->mclk_cbcr_last[3] = v;
        else if (off == CAMCC_MCLK4_CBCR) h->mclk_cbcr_last[4] = v;
        return;
    }
    if (region == QCOM_CAM_REG_CCI0 || region == QCOM_CAM_REG_CCI1) {
        const uint32_t i = (region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
        if (off == CCI2_RESET_CMD) {
            memset(h->cci_q_cnt[i], 0, sizeof(h->cci_q_cnt[i]));
            h->cci_st[i] = h->cci_reset_timeout ? 0U : CCI2_IRQ_RST_DONE_ACK;
        } else if (off == CCI2_IRQ_CLEAR_0) {
            h->cci_st[i] &= ~val;
        } else if (off == CCI2_HALT_REQ) {
            h->cci_st[i] |= CCI2_IRQ_M0_HALT_ACK | CCI2_IRQ_M1_HALT_ACK;
        } else if (off == CCI2_QUEUE_START) {
            for (uint32_t m = 0U; m < 2U; m++) {
                if (val & (1U << (m * 2U))) {
                    h->cci_q_cnt[i][m][0] = 0U;
                    h->cci_wr_cnt[i]++;
                    if (i == 1U && m == 1U && h->cci_last_slave[i] == 0x18U) ++h->gateway_writes;
                    if (h->cci_nack_countdown > 0U && !h->cci_nack_done) {
                        h->cci_nack_countdown--;
                        if (h->cci_nack_countdown == 0U) {
                            h->cci_nack_done = 1U;
                            h->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_NACK_ERR : CCI2_IRQ_M1_Q0_NACK_ERR;
                        } else {
                            h->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_REPORT : CCI2_IRQ_M1_Q0_REPORT;
                        }
                    } else {
                        h->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_Q0_REPORT : CCI2_IRQ_M1_Q0_REPORT;
                    }
                }
                if (val & (1U << (m * 2U + 1U))) {
                    h->cci_q_cnt[i][m][1] = 0U;
                    h->cci_rx_lvl[i] = 1U;
                    h->cci_st[i] = (m == 0U) ? CCI2_IRQ_M0_RD_DONE : CCI2_IRQ_M1_RD_DONE;
                }
            }
        } else {
            for (uint32_t m = 0U; m < 2U; m++) {
                for (uint32_t q = 0U; q < 2U; q++) {
                    if (off == CCI2_Q_LOAD_DATA(m, q)) {
                        if (h->cci_q_cnt[i][m][q] == 0U && (val & 0xFU) == CCI2_OP_SET_PARAM) {
                            h->cci_last_master[i] = m;
                            h->cci_last_slave[i]  = (val >> 4) & 0x7FU;
                        }
                        h->cci_q_cnt[i][m][q]++;
                    }
                }
            }
        }
        return;
    }
    if (region == QCOM_CAM_REG_CSID_LITE0 || region == QCOM_CAM_REG_CSID_LITE1) {
        const uint32_t i = (region == QCOM_CAM_REG_CSID_LITE1) ? 1U : 0U;
        if (off == CSID780_RST_CMD && !h->csid_reset_timeout) h->csid_top_st[i] = CSID780_TOP_IRQ_RESET_DONE;
        if (off == CSID780_TOP_IRQ_CLEAR) h->csid_top_st[i] &= ~val;
        if (off == CSID780_BUF_DONE_IRQ_CLEAR) h->csid_bd_st[i] &= ~val;
        if (off == CSID780_RDI_IRQ_CLEAR(0U)) h->csid_rdi_st[i] &= ~val;
        return;
    }
    if (region == QCOM_CAM_REG_VFE_LITE0 || region == QCOM_CAM_REG_VFE_LITE1) {
        const uint32_t i = (region == QCOM_CAM_REG_VFE_LITE1) ? 1U : 0U;
        if (off == VFE780_BUS_WM_IMAGE_ADDR(0U)) {
            h->vfe_addr[i] = val;
            h->vfe_updates[i]++;
        }
        if (off == VFE780_BUS_WM_CFG(0U)) h->vfe_cfg[i] = val;
        return;
    }
    if (is_csiphy_region(region)) {
        if (off == CSIPHY_SM8550_CMN_CTRL(5U)) h->csiphy_ctrl5[region] = val;
        if (off == CSIPHY_SM8550_CMN_CTRL(6U)) h->csiphy_ctrl6[region] = val;
        return;
    }
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off + 4U <= sizeof(gSmmu)) gSmmu[off / 4U] = val;
    }
}

static void nv_udelay(void *ctx, uint32_t us) { ((FakeNuwa *)ctx)->sleep_us += us; }
static void nv_msleep(void *ctx, uint32_t ms) { ((FakeNuwa *)ctx)->sleep_us += ms * 1000U; }
static int  nv_lock(void *ctx) { ((FakeNuwa *)ctx)->rsc_lock_cnt++; return 1; }
static void nv_unlock(void *ctx) { ((FakeNuwa *)ctx)->rsc_unlock_cnt++; }

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { put_le16(p, (uint16_t)v); put_le16(p + 2, (uint16_t)(v >> 16)); }

static const char *const kNuwaRailNames[] = {
    "bobb2", "smpg4", "smpg6", "ldoe1", "ldoe3",
    "ldom5", "ldom2", "ldom1", "ldom3", "ldom4",
    "ldoc1", "ldoc2", "ldob14", "ldob16"
};
static const uint32_t kNuwaRailMv[] = {
    3104U, 1350U, 1900U, 880U, 1200U,
    1800U, 1056U, 1104U, 2800U, 2800U,
    1056U, 1056U, 3104U, 3104U
};

static void build_nuwa_db(uint8_t *db, uint32_t sz)
{
    memset(db, 0, sz);
    put_le32(db + 4U, 0x0C0330DBU);
    const char *names[20];
    names[0] = "xo.lvl"; names[1] = "mxc.lvl"; names[2] = "mmcx.lvl";
    for (uint32_t i = 0U; i < 14U; i++) names[3U + i] = kNuwaRailNames[i];
    names[17] = "CN0"; names[18] = "MM0"; names[19] = "MM1";
    put_le16(db + 8U, 1U);
    put_le16(db + 10U, 0U);
    put_le16(db + 12U, 0x400U);
    put_le16(db + 14U, 20U);
    for (uint32_t i = 0U; i < 20U; i++) {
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
        } else {
            put_le16(ent + 20U, 0U);
            put_le16(ent + 22U, 0U);
        }
    }
}

static int rpmh_log_has(const FakeNuwa *h, uint32_t addr, uint32_t data)
{
    for (uint32_t i = 0U; i < h->rpmh_log_cnt; i++) {
        if (h->rpmh_log[i][0] == addr && h->rpmh_log[i][1] == data) return 1;
    }
    return 0;
}

static uint32_t camcc_val(const FakeNuwa *h, uint32_t off) { return h->camcc[off / 4U]; }

static void assert_tlmm_mclk(const FakeNuwa *h, uint32_t gpio, uint32_t drv_ma, int egpio)
{
    uint32_t expect = (1U << 2) | ((drv_ma >= 4U ? 1U : 0U) << 6);
    if (egpio) expect |= (1U << 12);
    assert(h->tlmm_ctl[gpio] == expect);
}

static void assert_tlmm_cci(const FakeNuwa *h, uint32_t gpio, int egpio)
{
    uint32_t expect = (1U << 2) | (1U << 13);
    if (egpio) expect |= (1U << 12);
    assert(h->tlmm_ctl[gpio] == expect);
}

static void assert_power_pins(const FakeNuwa *h, uint32_t reset, const uint8_t *ldos,
                              uint32_t ldo_cnt, uint32_t mclk_gpio, uint32_t mclk_drv,
                              uint32_t mclk_id, int on)
{
    assert(h->tlmm_io[reset] == (on ? 2U : 0U));
    for (uint32_t i = 0U; i < ldo_cnt; i++) assert(h->tlmm_io[ldos[i]] == (on ? 2U : 0U));
    assert_tlmm_mclk(h, mclk_gpio, mclk_drv, mclk_gpio == 104U);
    assert((h->mclk_cbcr_last[mclk_id] & 1U) == (on ? 1U : 0U));
}

static void assert_stream_parked(const FakeNuwa *h, const QcomCamPipeline *p, uint32_t idx)
{
    const QcomCamStreamState *s = &p->streams[idx];
    const QcomCamSensorDesc *d = qcom_cam_sensor_desc(s->sensor_id);
    assert(d && s->streaming == 0 && p->sensors_awake == 0U && p->shared_dma_owner == 0U);
    assert(s->dma_shared == 0U && s->dma_bytes == 0U);
    assert(!s->dma_va[0] && !s->dma_va[1] && !s->dma_pa[0] && !s->dma_pa[1]);
    assert(h->vfe_cfg[d->vfe_region == QCOM_CAM_REG_VFE_LITE1] == 0U);
    assert(h->csiphy_ctrl5[d->csiphy_region] == 0U && h->csiphy_ctrl6[d->csiphy_region] == 0U);
    assert_power_pins(h, d->reset_gpio, d->ldo_gpios, d->ldo_gpio_count,
                      d->mclk_gpio, d->mclk_drv_ma, d->mclk_id, 0);
}

int main(void)
{
    assert(qcom_cam_board_select(QCOM_CAM_BOARD_NUWA) == 0);
    assert(qcom_cam_board_current() == QCOM_CAM_BOARD_NUWA);
    assert(qcom_cam_board_is(QCOM_CAM_BOARD_NUWA));
    assert(strcmp(qcom_cam_board_name(), "nuwa") == 0);
    assert(qcom_cam_board_mclk_hz() == 19200000U);
    assert(qcom_cam_board_active_streams() == 4U);
    assert(qcom_cam_mclk_rcgr_reg(1U) == CAMCC_MCLK1_RCGR);
    assert(qcom_cam_mclk_rcgr_reg(2U) == CAMCC_MCLK2_RCGR);
    assert(qcom_cam_mclk_rcgr_reg(3U) == CAMCC_MCLK3_RCGR);
    assert(qcom_cam_mclk_rcgr_reg(4U) == CAMCC_MCLK4_RCGR);
    assert(qcom_cam_mclk_rcgr_reg(0U) == 0U && qcom_cam_mclk_rcgr_reg(5U) == 0U);
    assert(qcom_cam_mclk_cbcr_reg(1U) == CAMCC_MCLK1_CBCR);
    assert(qcom_cam_mclk_cbcr_reg(2U) == CAMCC_MCLK2_CBCR);
    assert(qcom_cam_mclk_cbcr_reg(3U) == CAMCC_MCLK3_CBCR);
    assert(qcom_cam_mclk_cbcr_reg(4U) == CAMCC_MCLK4_CBCR);
    assert(qcom_cam_mclk_cbcr_reg(0U) == 0U && qcom_cam_mclk_cbcr_reg(5U) == 0U);

    /* 1. nuwa descriptor table (4 sensors, depth absent) */
    const QcomCamSensorDesc *wide = qcom_cam_sensor_desc(QCOM_CAM_REAR_MAIN);
    const QcomCamSensorDesc *front = qcom_cam_sensor_desc(QCOM_CAM_FRONT);
    const QcomCamSensorDesc *tele = qcom_cam_sensor_desc(QCOM_CAM_REAR_TELE);
    const QcomCamSensorDesc *ultra = qcom_cam_sensor_desc(QCOM_CAM_REAR_ULTRA);
    assert(wide && front && tele && ultra);
    assert(qcom_cam_sensor_desc(QCOM_CAM_REAR_DEPTH) == NULL);
    assert(qcom_cam_sensor_desc(QCOM_CAM_SENSOR_COUNT) == NULL);

    assert(wide->facing == 1U && wide->cci_region == QCOM_CAM_REG_CCI0 && wide->cci_master == 1U);
    assert(wide->i2c_addr7 == 0x10U && wide->csiphy_id == 2U && wide->csiphy_region == QCOM_CAM_REG_CSIPHY2);
    assert(wide->csid_region == QCOM_CAM_REG_CSID_LITE0 && wide->vfe_region == QCOM_CAM_REG_VFE_LITE0);
    assert(wide->reset_gpio == NUWA_CAM_GPIO_RST_WIDE && wide->mclk_id == 2U && wide->mclk_gpio == NUWA_CAM_GPIO_MCLK2);
    assert(wide->mclk_drv_ma == 2U && wide->ldo_gpio_count == 3U);
    assert(wide->ldo_gpios[0] == NUWA_CAM_GPIO_AVDD_WIDE1 && wide->ldo_gpios[1] == NUWA_CAM_GPIO_AVDD_WIDE2 &&
           wide->ldo_gpios[2] == NUWA_CAM_GPIO_VAF_WIDE);
    assert(wide->raw_width == IMX989_RAW_WIDTH && wide->raw_height == IMX989_RAW_HEIGHT &&
           wide->raw_stride == IMX989_RAW_STRIDE && wide->raw_bytes == IMX989_RAW_BYTES);
    assert(wide->bayer_fmt == QCOM_CAM_BAYER_RGGB && wide->chip_id_reg == 0x0016U && wide->expected_chip_id == 0x0989U);
    assert(wide->csid_spi == SM8550_CAM_SPI_CSID_LITE0 && wide->vfe_spi == SM8550_CAM_SPI_VFE_LITE0 &&
           wide->csiphy_spi == SM8550_CAM_SPI_CSIPHY2);
    assert(wide->stream_port_type == NUWA_PORT_BACK_WIDE && wide->table_kind == QCOM_CAM_TABLE_NUWA);
    assert(wide->flags == QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED);
    assert(wide->cphy && wide->csi_lanes == 3U && wide->lane_assign == 0x0210U);
    assert(wide->settle_count == 30U && wide->link_freq_hz == 2947200000ULL);

    assert(front->facing == 0U && front->cci_region == QCOM_CAM_REG_CCI1 && front->cci_master == 1U);
    assert(front->i2c_addr7 == 0x10U && front->csiphy_id == 4U && front->csiphy_region == QCOM_CAM_REG_CSIPHY4);
    assert(front->csid_region == QCOM_CAM_REG_CSID_LITE1 && front->vfe_region == QCOM_CAM_REG_VFE_LITE1);
    assert(front->reset_gpio == NUWA_CAM_GPIO_RST_FRONT && front->mclk_id == 4U && front->mclk_gpio == NUWA_CAM_GPIO_MCLK4);
    assert(front->mclk_drv_ma == 4U && front->ldo_gpio_count == 0U);
    assert(front->raw_width == OV32C_RAW_WIDTH && front->raw_height == OV32C_RAW_HEIGHT &&
           front->raw_stride == OV32C_RAW_STRIDE && front->raw_bytes == OV32C_RAW_BYTES);
    assert(front->bayer_fmt == QCOM_CAM_BAYER_BGGR && front->chip_id_reg == 0x300AU && front->expected_chip_id == 0x563243U);
    assert(front->stream_port_type == NUWA_PORT_FRONT && front->table_kind == QCOM_CAM_TABLE_NUWA);

    assert(tele->facing == 1U && tele->cci_region == QCOM_CAM_REG_CCI0 && tele->cci_master == 0U);
    assert(tele->i2c_addr7 == 0x2DU && tele->csiphy_id == 3U && tele->csiphy_region == QCOM_CAM_REG_CSIPHY3);
    assert(tele->reset_gpio == NUWA_CAM_GPIO_RST_TELE && tele->mclk_id == 3U && tele->mclk_gpio == NUWA_CAM_GPIO_MCLK3);
    assert(tele->mclk_drv_ma == 4U && tele->ldo_gpio_count == 1U && tele->ldo_gpios[0] == NUWA_CAM_GPIO_AVDD_TELE);
    assert(tele->raw_width == S5KJN1_RAW_WIDTH && tele->raw_height == S5KJN1_RAW_HEIGHT &&
           tele->raw_stride == S5KJN1_RAW_STRIDE && tele->raw_bytes == S5KJN1_RAW_BYTES);
    assert(tele->bayer_fmt == QCOM_CAM_BAYER_GRBG && tele->expected_chip_id == 0x38E1U);
    assert(tele->stream_port_type == NUWA_PORT_BACK_TELE && tele->table_kind == QCOM_CAM_TABLE_NUWA &&
           tele->flags == QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED);

    assert(ultra->facing == 1U && ultra->cci_region == QCOM_CAM_REG_CCI1 && ultra->cci_master == 0U);
    assert(ultra->i2c_addr7 == 0x3DU && ultra->csiphy_id == 5U && ultra->csiphy_region == QCOM_CAM_REG_CSIPHY5);
    assert(ultra->reset_gpio == NUWA_CAM_GPIO_RST_ULTRA && ultra->mclk_id == 1U && ultra->mclk_gpio == NUWA_CAM_GPIO_MCLK1);
    assert(ultra->mclk_drv_ma == 4U && ultra->ldo_gpio_count == 1U && ultra->ldo_gpios[0] == NUWA_CAM_GPIO_AVDD_ULTRA);
    assert(ultra->stream_port_type == NUWA_PORT_BACK_ULTRA && ultra->table_kind == QCOM_CAM_TABLE_NUWA &&
           ultra->flags == QCOM_CAM_SENSOR_FLAG_ID_UNVERIFIED);

    /* No fallback to sheng, including for the two different JN1 modules. */
    uint32_t cnt = 0U;
    const uint32_t init_count[] = { 297U, 1614U, 39U, 39U };
    const uint32_t mode_count[] = { 160U, 71U, 279U, 277U };
    const uint32_t start_count[] = { 458U, 1686U, 320U, 319U };
    for (unsigned i = 0; i < 4U; ++i) {
        assert(qcom_cam_sensor_table((QcomCamSensorId)i, 0, &cnt) && cnt == init_count[i]);
        assert(qcom_cam_sensor_table((QcomCamSensorId)i, 1, &cnt) && cnt == mode_count[i]);
    }
    assert(!front->cphy && front->chip_id_val_bytes == 3U && front->settle_count == 28U);
    assert(!tele->cphy && !ultra->cphy && tele->settle_count == 38U && ultra->settle_count == 38U);
    assert(qcom_cam_sensor_dma_bytes() == ((IMX989_RAW_BYTES + 16383U) & ~16383U));
    assert(qcom_cam_sensor_dma_bytes() == 11796480U);

    /* 2. Full nuwa bring-up: 14 rails, 3 BCMs, CAMCC MCLK/CSIPHY clocks, TLMM */
    uint8_t db[4096];
    build_nuwa_db(db, sizeof(db));
    FakeNuwa hw;
    memset(&hw, 0, sizeof(hw));
    const QcomCamOps ops = { &hw, nv_rd, nv_wr, nv_udelay, nv_msleep, NULL, NULL, nv_lock, nv_unlock };

    QcomCamBringupState st;
    assert(qcom_cam_hw_power_up(&ops, db, sizeof(db), 2U, &st) == 0);
    assert(st.rpmh_mask == 0xFFFFFU); /* bits 0..2 ARC, 3..16 rails, 17..19 BCM */
    assert(st.cci_clk_37m5 == 1U);
    assert(hw.rpmh_tx_cnt == 3U + 14U * 3U + 3U);
    assert(hw.rsc_irqen_writes == 0U);
    assert(hw.rsc_lock_cnt == hw.rpmh_tx_cnt && hw.rsc_unlock_cnt == hw.rpmh_tx_cnt);

    /* Exact rail votes: HPM=7, voltage=mv, ENABLE=1 for each of the 14 rails */
    for (uint32_t i = 0U; i < 14U; i++) {
        const uint32_t addr = 0x30000U + 0x100U * (3U + i);
        assert(rpmh_log_has(&hw, addr + 8U, 7U));
        assert(rpmh_log_has(&hw, addr, kNuwaRailMv[i]));
        assert(rpmh_log_has(&hw, addr + 4U, 1U));
    }
    /* Exact BCM one-hot votes (CN0 / MM0 / MM1) */
    assert(rpmh_log_has(&hw, 0x31100U, 0x60004001U));
    assert(rpmh_log_has(&hw, 0x31200U, 0x61000400U));
    assert(rpmh_log_has(&hw, 0x31300U, 0x60000001U));

    /* nuwa MCLK1..4 = 19.2 MHz from BI_TCXO (src 0, hid 1) */
    assert(camcc_val(&hw, CAMCC_MCLK1_RCGR + 4U) == 0x0001U);
    assert(camcc_val(&hw, CAMCC_MCLK2_RCGR + 4U) == 0x0001U);
    assert(camcc_val(&hw, CAMCC_MCLK3_RCGR + 4U) == 0x0001U);
    assert(camcc_val(&hw, CAMCC_MCLK4_RCGR + 4U) == 0x0001U);
    /* CSI2/CSI3 timer = PLL0_EVEN/1.5 (src 2, hid 2); CSI4/CSI5 = PLL0_ODD/1 (src 3, hid 1) */
    assert(camcc_val(&hw, CAMCC_CSI2PHYTIMER_RCGR + 4U) == 0x0202U);
    assert(camcc_val(&hw, CAMCC_CSI3PHYTIMER_RCGR + 4U) == 0x0202U);
    assert(camcc_val(&hw, CAMCC_CSI4PHYTIMER_RCGR + 4U) == 0x0301U);
    assert(camcc_val(&hw, CAMCC_CSI5PHYTIMER_RCGR + 4U) == 0x0301U);
    /* CSIPHY2..5 + timers enabled; MCLK1..4 stay gated until per-sensor power */
    assert(camcc_val(&hw, CAMCC_CSIPHY2_CBCR) == 1U && camcc_val(&hw, CAMCC_CSIPHY3_CBCR) == 1U);
    assert(camcc_val(&hw, CAMCC_CSIPHY4_CBCR) == 1U && camcc_val(&hw, CAMCC_CSIPHY5_CBCR) == 1U);
    assert(camcc_val(&hw, CAMCC_CSI2PHYTIMER_CBCR) == 1U && camcc_val(&hw, CAMCC_CSI3PHYTIMER_CBCR) == 1U);
    assert(camcc_val(&hw, CAMCC_CSI4PHYTIMER_CBCR) == 1U && camcc_val(&hw, CAMCC_CSI5PHYTIMER_CBCR) == 1U);
    for (uint32_t m = 1U; m <= 4U; m++) assert(hw.mclk_cbcr_last[m] == 0U);

    /* TLMM: all 4 resets + 5 LDO GPIOs driven LOW, MCLK1..4 muxed func 1, 8 CCI pins func 1 + pull-up */
    const uint32_t resets[4] = { NUWA_CAM_GPIO_RST_WIDE, NUWA_CAM_GPIO_RST_TELE,
                                 NUWA_CAM_GPIO_RST_ULTRA, NUWA_CAM_GPIO_RST_FRONT };
    const uint32_t ldos[5] = { NUWA_CAM_GPIO_AVDD_WIDE1, NUWA_CAM_GPIO_AVDD_WIDE2, NUWA_CAM_GPIO_VAF_WIDE,
                               NUWA_CAM_GPIO_AVDD_TELE, NUWA_CAM_GPIO_AVDD_ULTRA };
    for (uint32_t i = 0U; i < 4U; i++) {
        assert(hw.tlmm_io[resets[i]] == 0U);
        assert(hw.tlmm_ctl[resets[i]] == ((1U << 9) | (0U << 6)));
    }
    for (uint32_t i = 0U; i < 5U; i++) {
        assert(hw.tlmm_io[ldos[i]] == 0U);
        assert(hw.tlmm_ctl[ldos[i]] == (1U << 9));
    }
    assert_tlmm_mclk(&hw, NUWA_CAM_GPIO_MCLK1, 4U, 0);
    assert_tlmm_mclk(&hw, NUWA_CAM_GPIO_MCLK2, 2U, 0);
    assert_tlmm_mclk(&hw, NUWA_CAM_GPIO_MCLK3, 4U, 0);
    assert_tlmm_mclk(&hw, NUWA_CAM_GPIO_MCLK4, 4U, 1);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI0_0_SDA, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI0_0_SCL, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI0_1_SDA, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI0_1_SCL, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI1_0_SDA, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI1_0_SCL, 0);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI1_1_SDA, 1);
    assert_tlmm_cci(&hw, NUWA_CAM_GPIO_CCI1_1_SCL, 1);

    /* 3. Per-sensor power on/off and CCI probe (bus/master/address/chip ID) */
    const QcomCamSensorDesc *descs[4] = { wide, front, tele, ultra };
    const uint32_t expect_ids[4] = { 0x0989U, 0x563243U, 0x38E1U, 0x38E1U };
    for (uint32_t i = 0U; i < 4U; i++) {
        const QcomCamSensorDesc *d = descs[i];
        const uint32_t before = hw.sleep_us;
        assert(qcom_cam_sensor_power(&ops, d->id, 1) == 0U);
        assert(hw.sleep_us - before == 30000U); /* 10 ms + 20 ms */
        assert_power_pins(&hw, d->reset_gpio, d->ldo_gpios, d->ldo_gpio_count,
                          d->mclk_gpio, d->mclk_drv_ma, d->mclk_id, 1);
        uint32_t got = 0U;
        assert(qcom_cam_sensor_probe(&ops, d->id, &got) == 0U);
        assert(got == expect_ids[i]);
        if (i == 1U) assert(hw.gateway_writes == 2U);
        assert(qcom_cam_sensor_set_exposure(&ops, d->id, 512U) == 0U);
        assert(qcom_cam_sensor_set_gain(&ops, d->id, 256U) == 0U);
        const uint32_t bus = (d->cci_region == QCOM_CAM_REG_CCI1) ? 1U : 0U;
        assert(hw.cci_last_master[bus] == d->cci_master);
        assert(hw.cci_last_slave[bus] == d->i2c_addr7);
        assert(qcom_cam_sensor_power(&ops, d->id, 0) == 0U);
        assert_power_pins(&hw, d->reset_gpio, d->ldo_gpios, d->ldo_gpio_count,
                          d->mclk_gpio, d->mclk_drv_ma, d->mclk_id, 0);
    }
    /* Wrong chip ID detection */
    hw.bad_id = 1U;
    uint32_t bad = 0U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_MAIN, &bad) == 0xDEAD1000U);
    assert(bad == 0U);
    hw.bad_id = 0U;

    /* 4. Pipeline bring-up probes all 4 sensors and leaves them parked */
    memset(&hw, 0, sizeof(hw));
    memset(gSmmu, 0, sizeof(gSmmu));
    gSmmu[0x000U / 4U] = 0x002F0406U; /* SCR0.CLIENTPD=0: translation enabled */
    gSmmu[0x020U / 4U] = 0x4C017E69U; /* SIDR0: bit30=1, num_smr=105 */
    gSmmu[0x024U / 4U] = 0x60000046U; /* SIDR1: num_page=128, num_cb=70 */
    gSmmu[0x028U / 4U] = 0x00005111U; /* SIDR2: IAS=OAS=UBS=36-bit, VA64=1 */
    for (uint32_t i = 0U; i < 105U; i++) gSmmu[(0x0C00U + 4U * i) / 4U] = 0x00020000U;
    gSmmu[(0x0800U + 4U * 103U) / 4U] = 0x80001401U; /* occupied non-camera entry */
    gSmmu[(0x0C00U + 4U * 103U) / 4U] = 69U;
    gSmmu[(0x0800U + 4U * 104U) / 4U] = 0x80000060U;
    gSmmu[(0x0C00U + 4U * 104U) / 4U] = 69U;
    gSmmu[(0x1000U + 4U * 69U) / 4U] = 0x00010000U;
    gSmmu[(0x1800U + 4U * 69U) / 4U] = 1U;
    QcomCamPipeline pipe;
    qcom_cam_pipeline_init(&pipe, &ops);
    assert(pipe.active_streams == 4U);
    assert(pipe.streams[0].sensor_id == QCOM_CAM_REAR_MAIN && pipe.streams[1].sensor_id == QCOM_CAM_FRONT);
    assert(pipe.streams[2].sensor_id == QCOM_CAM_REAR_TELE && pipe.streams[3].sensor_id == QCOM_CAM_REAR_ULTRA);
    assert(qcom_cam_pipeline_bringup(&pipe, db, sizeof(db), 2U) == 0);
    assert(pipe.powered_up == 1U && pipe.sensors_awake == 0U);
    assert(pipe.cci0_ver == 0x01020000U && pipe.cci1_ver == 0x01020000U);
    assert(pipe.cci0_rst_ok == 1U && pipe.cci1_rst_ok == 1U);
    for (uint32_t i = 0U; i < 4U; i++) {
        assert(pipe.streams[i].probed == 1U && pipe.streams[i].probe_err == 0U);
        assert(pipe.streams[i].chip_id == expect_ids[i]);
    }
    for (uint32_t i = 0U; i < 4U; i++) {
        assert(hw.tlmm_io[resets[i]] == 0U);
        assert(hw.tlmm_io[ldos[i]] == 0U);
    }
    for (uint32_t m = 1U; m <= 4U; m++) assert(hw.mclk_cbcr_last[m] == 0U);

    /* 4b. wh1stl3 raw ID mismatch semantics: tele raw 0x5b38; ultra wh1stl3 log
     * 0x3d7b38 decodes as (hit_i2c_addr 0x3D << 16) | raw_id 0x7b38
     * (.tmp/wh1stl3-nuwa/NuwaCamera.cpp:481), not a 24-bit chip ID. Neither may
     * be coerced to 0x38E1: probe returns 0xDEAD1000 with the raw 16-bit value in
     * out_id, and pipeline bringup records probed=0/probe_err/chip_id. */
    hw.cci_id_override[0][0] = 0x00385B00U; /* CCI0 M0 2-byte BE 0x5b,0x38 -> 0x5B38 */
    hw.cci_id_override[1][0] = 0x3D387B00U; /* CCI1 M0 bytes 7b,38 (+hitAddr 3d) -> 0x7B38 */
    const uint8_t wh_ultra_raw[3] = { 0x3DU, 0x7BU, 0x38U };
    assert(qcom_cam_parse_be_id(wh_ultra_raw, 3U) == 0x3D7B38U);
    uint32_t direct_id = 0U;
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_TELE, &direct_id) == 0xDEAD1000U &&
           direct_id == 0x5B38U);
    assert(qcom_cam_sensor_probe(&ops, QCOM_CAM_REAR_ULTRA, &direct_id) == 0xDEAD1000U &&
           direct_id == 0x7B38U);
    QcomCamPipeline probe_pipe;
    qcom_cam_pipeline_init(&probe_pipe, &ops);
    assert(qcom_cam_pipeline_bringup(&probe_pipe, db, sizeof(db), 2U) == 0);
    assert(probe_pipe.streams[0].probed == 1U && probe_pipe.streams[0].chip_id == 0x0989U);
    assert(probe_pipe.streams[1].probed == 1U && probe_pipe.streams[1].chip_id == 0x563243U);
    assert(probe_pipe.streams[2].probed == 0U && probe_pipe.streams[2].probe_err == 0xDEAD1000U &&
           probe_pipe.streams[2].chip_id == 0x5B38U);
    assert(probe_pipe.streams[3].probed == 0U && probe_pipe.streams[3].probe_err == 0xDEAD1000U &&
           probe_pipe.streams[3].chip_id == 0x7B38U);
    hw.cci_id_override[0][0] = 0U;
    hw.cci_id_override[1][0] = 0U;

    /* 5. Tele S5KJN1 (idx=2) streaming: power, SMMU 0x800/0x820, tables, IRQ, debayer */
    const uint32_t dma_sz = qcom_cam_sensor_dma_bytes();
    uint8_t *buf0 = (uint8_t *)calloc(1, dma_sz);
    uint8_t *buf1 = (uint8_t *)calloc(1, dma_sz);
    assert(buf0 && buf1);
    const uint64_t pa0 = 0x0000000200000000ULL;
    const uint64_t pa1 = 0x0000000201000000ULL;
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(pipe.shared_dma_owner == 3U);
    assert(qcom_cam_pipeline_attach_dma(&pipe, 3U, buf0, pa0, buf1, pa1, dma_sz, 1) == -4);
    assert(qcom_cam_pipeline_start(&pipe, 2U) == 0);
    assert(pipe.streams[2].streaming == 1 && pipe.sensors_awake == 1U);
    assert(pipe.smmu_cb == 0U);
    assert(gSmmu[(0x0800U + 4U * 102U) / 4U] == 0x80000800U);
    assert(gSmmu[(0x0800U + 4U * 101U) / 4U] == 0x80000820U);
    assert(gSmmu[(0x0800U + 4U * 9U) / 4U] == 0U);
    assert(hw.rsc_lock_cnt == hw.rsc_unlock_cnt);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 2U);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_AVDD_TELE] == 2U);
    assert((hw.mclk_cbcr_last[3] & 1U) == 1U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 1U && hw.csiphy_ctrl5[QCOM_CAM_REG_CSIPHY3] != 0U);
    assert(hw.vfe_addr[0] == (uint32_t)(pa0 >> 8));
    assert(pipe.streams[2].sensor_wr_ok == start_count[2] && pipe.streams[2].sensor_wr_err == 0U);

    int ready = 0;
    hw.csid_bd_st[0] = CSID780_LITE_BUF_DONE_RDI(0U);
    assert(qcom_cam_pipeline_isr(&pipe, 2U, &ready) == 1 && ready == 1);
    assert(pipe.streams[2].hw_frames == 1U && pipe.streams[2].ready_buf == 0U && pipe.streams[2].active_buf == 1U);
    assert(hw.vfe_addr[0] == (uint32_t)(pa1 >> 8));

    /* Fill completed buffer 0 with solid gray RAW10 -> NV12/YUY2 debayer */
    for (uint32_t y = 0U; y < S5KJN1_RAW_HEIGHT; y++) {
        uint8_t *row = buf0 + (size_t)y * S5KJN1_RAW_STRIDE;
        for (uint32_t x = 0U; x < S5KJN1_RAW_WIDTH; x += 4U) {
            qcom_cam_raw10_pack4(row + (x >> 2) * 5U, 300U, 300U, 300U, 300U);
        }
    }
    uint8_t nv12[64U * 48U * 3U / 2U];
    assert(qcom_cam_pipeline_copy_nv12(&pipe, 2U, nv12, 64U, 48U) == 0);
    assert(nv12[64U * 48U] >= 126U && nv12[64U * 48U] <= 130U);
    uint8_t yuy2[64U * 48U * 2U];
    assert(qcom_cam_pipeline_copy_yuy2(&pipe, 2U, yuy2, 64U, 48U) == 0);
    assert(yuy2[0] == nv12[0] && yuy2[1] == nv12[64U * 48U]);

    qcom_cam_pipeline_stop(&pipe, 2U);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && hw.tlmm_io[NUWA_CAM_GPIO_AVDD_TELE] == 0U);
    assert((hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);

    /* 6. Ultra S5KJN1 (idx=3) on CCI1/CSIPHY5/CSID_LITE1/VFE_LITE1 */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 3U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_start(&pipe, 3U) == 0);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_ULTRA] == 2U && hw.tlmm_io[NUWA_CAM_GPIO_AVDD_ULTRA] == 2U);
    assert((hw.mclk_cbcr_last[1] & 1U) == 1U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY5] == 1U);
    assert(hw.vfe_addr[1] == (uint32_t)(pa0 >> 8));
    assert(pipe.streams[3].sensor_wr_ok == start_count[3]);
    hw.csid_bd_st[1] = CSID780_LITE_BUF_DONE_RDI(0U);
    assert(qcom_cam_pipeline_isr(&pipe, 3U, &ready) == 1 && ready == 1);
    assert(pipe.streams[3].hw_frames == 1U && hw.vfe_addr[1] == (uint32_t)(pa1 >> 8));
    qcom_cam_pipeline_stop(&pipe, 3U);
    assert(pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);

    /* 6a. CSID_LITE reset timeout (-1) aborts start with -7 before VFE/stream config,
     * rolling back CSIPHY/sensor power/MCLK/shared DMA. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    hw.csid_reset_timeout = 1U;
    hw.watch_streaming = &pipe.streams[2].streaming;
    hw.streaming_seen_in_cleanup = 0U;
    const uint32_t vfe_before_csid_fail = hw.vfe_updates[0];
    assert(QCOM_CAM_START_ERR_CSID_RESET == -7);
    assert(qcom_cam_pipeline_start(&pipe, 2U) == QCOM_CAM_START_ERR_CSID_RESET);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.streaming_seen_in_cleanup == 0U); /* streaming cleared before cleanup MMIO */
    hw.watch_streaming = NULL;
    assert(pipe.streams[2].csid_ver == 0x07080000U);
    assert(hw.vfe_updates[0] == vfe_before_csid_fail); /* VFE never started */
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && hw.tlmm_io[NUWA_CAM_GPIO_AVDD_TELE] == 0U);
    assert((hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);
    hw.csid_reset_timeout = 0U;

    /* The ID register pointer consumes one write. NACK the first indirect
     * 0x6f12 write after nine successful writes; do not retry or continue. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    hw.cci_nack_countdown = 11U;
    hw.cci_nack_done = 0U;
    hw.watch_streaming = &pipe.streams[2].streaming;
    hw.streaming_seen_in_cleanup = 0U;
    assert(QCOM_CAM_START_ERR_SENSOR == -6);
    assert(qcom_cam_pipeline_start(&pipe, 2U) == QCOM_CAM_START_ERR_SENSOR);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.streaming_seen_in_cleanup == 0U); /* ISR gate cleared before VFE/CSIPHY teardown */
    hw.watch_streaming = NULL;
    assert(pipe.streams[2].sensor_wr_err == CCI2_IRQ_M0_Q0_NACK_ERR);
    assert(pipe.streams[2].sensor_wr_ok == 9U);
    assert(hw.vfe_cfg[0] == 0U); /* VFE WM stopped */
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && hw.tlmm_io[NUWA_CAM_GPIO_AVDD_TELE] == 0U);
    assert((hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);

    /* 6c. Early S5KJN1 setup write NACK (not retried by write_table) must also fold
     * into s_err and fail the start. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    hw.cci_nack_countdown = 2U; /* first 0x6028 write NACKs */
    hw.cci_nack_done = 0U;
    hw.watch_streaming = &pipe.streams[2].streaming;
    hw.streaming_seen_in_cleanup = 0U;
    assert(qcom_cam_pipeline_start(&pipe, 2U) == QCOM_CAM_START_ERR_SENSOR);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.streaming_seen_in_cleanup == 0U);
    hw.watch_streaming = NULL;
    assert(pipe.streams[2].sensor_wr_err == CCI2_IRQ_M0_Q0_NACK_ERR);
    assert(pipe.streams[2].sensor_wr_ok == 0U);
    assert(hw.vfe_cfg[0] == 0U);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && (hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);

    /* 6d. CCI reset_init ack timeout is also a hard failure (-6) with full cleanup. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    hw.cci_reset_timeout = 1U;
    hw.watch_streaming = &pipe.streams[2].streaming;
    hw.streaming_seen_in_cleanup = 0U;
    assert(qcom_cam_pipeline_start(&pipe, 2U) == QCOM_CAM_START_ERR_SENSOR);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.streaming_seen_in_cleanup == 0U);
    hw.watch_streaming = NULL;
    assert(pipe.streams[2].sensor_wr_err == CCI2_ERR_TIMEOUT && pipe.streams[2].sensor_wr_ok == 0U);
    assert(hw.vfe_cfg[0] == 0U);
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && (hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);
    hw.cci_reset_timeout = 0U;

    /* 6d2. VFE WM start failure (PA+frame > VFE780_MAX_PA) must still stop partially
     * programmed VFE registers (vfe_on=1 cleanup) and roll back everything else. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    pipe.streams[2].dma_pa[0] = VFE780_MAX_PA - 0x1000ULL; /* aligned, exceeds max with frame */
    hw.vfe_cfg[0] = 0xDEADBEEFU;
    hw.watch_streaming = &pipe.streams[2].streaming;
    hw.streaming_seen_in_cleanup = 0U;
    assert(QCOM_CAM_START_ERR_VFE == -5);
    assert(qcom_cam_pipeline_start(&pipe, 2U) == QCOM_CAM_START_ERR_VFE);
    assert(hw.vfe_cfg[0] == 0U); /* vfe_wm_stop invoked even though wm_start failed */
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);
    assert(hw.streaming_seen_in_cleanup == 0U);
    hw.watch_streaming = NULL;
    assert(hw.tlmm_io[NUWA_CAM_GPIO_RST_TELE] == 0U && (hw.mclk_cbcr_last[3] & 1U) == 0U);
    assert(hw.csiphy_ctrl6[QCOM_CAM_REG_CSIPHY3] == 0U);

    /* 6e. Retry after all failure cleanups must succeed normally. */
    assert(qcom_cam_pipeline_attach_dma(&pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_start(&pipe, 2U) == 0);
    assert(pipe.streams[2].streaming == 1 && pipe.streams[2].sensor_wr_err == 0U &&
           pipe.streams[2].sensor_wr_ok == start_count[2] && hw.vfe_cfg[0] != 0U);
    qcom_cam_pipeline_stop(&pipe, 2U);
    assert(pipe.streams[2].streaming == 0 && pipe.shared_dma_owner == 0U && pipe.sensors_awake == 0U);

    /* A mismatched ID aborts before the mode. A subsequent cold probe
     * supersedes the failed enumeration only after an actual new read. */
    hw.cci_id_override[0][0] = 0x00385B00U;
    assert(qcom_cam_pipeline_attach_dma(&probe_pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_start(&probe_pipe, 2U) == QCOM_CAM_START_ERR_SENSOR);
    assert(probe_pipe.streams[2].sensor_wr_ok == 0U && probe_pipe.streams[2].chip_id == 0x5b38U);
    assert_stream_parked(&hw, &probe_pipe, 2U);
    hw.cci_id_override[0][0] = 0U;
    assert(qcom_cam_pipeline_attach_dma(&probe_pipe, 2U, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
    assert(qcom_cam_pipeline_start(&probe_pipe, 2U) == 0);
    assert(probe_pipe.streams[2].probed && probe_pipe.streams[2].chip_id == 0x38e1U);
    qcom_cam_pipeline_stop(&probe_pipe, 2U);
    assert_stream_parked(&hw, &probe_pipe, 2U);

    /* 7. Two failed probes, successful start, IRQ and release on both shared paths. */
    for (uint32_t lite = 0U; lite < 2U; lite++) {
        const uint32_t primary = lite;  /* IMX989 / OV32C */
        const uint32_t peer = lite + 2U;
        const QcomCamStreamState *s = &pipe.streams[primary];
        hw.bad_id = 1U;
        for (uint32_t attempt = 0U; attempt < 2U; attempt++) {
            const uint32_t writes = hw.cci_wr_cnt[lite];
            assert(qcom_cam_pipeline_attach_dma(&pipe, primary, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
            hw.watch_streaming = &s->streaming;
            assert(qcom_cam_pipeline_start(&pipe, primary) == QCOM_CAM_START_ERR_SENSOR);
            hw.watch_streaming = NULL;
            assert(!hw.streaming_seen_in_cleanup && !s->probed && !s->capture_armed);
            assert(s->sensor_wr_err == 0xDEAD1000U && s->sensor_wr_ok == 0U);
            assert(hw.cci_wr_cnt[lite] == writes + (lite ? 3U : 1U));
            assert_stream_parked(&hw, &pipe, primary);
        }
        hw.bad_id = 0U;
        assert(qcom_cam_pipeline_attach_dma(&pipe, primary, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
        assert(!qcom_cam_pipeline_start(&pipe, primary));
        assert(s->probed && s->capture_armed && s->sensor_wr_ok == start_count[primary]);
        assert(hw.csiphy_ctrl5[descs[primary]->csiphy_region] == (lite ? 0xd5U : 0x2aU));
        uint32_t which = 9U;
        assert(qcom_cam_pipeline_ready_buf(&pipe, primary, &which) < 0);
        hw.csid_bd_st[lite] = CSID780_LITE_BUF_DONE_RDI(0U);
        assert(qcom_cam_pipeline_isr(&pipe, primary, &ready) == 1 && ready == 1);
        assert(qcom_cam_pipeline_ready_buf(&pipe, primary, &which) == 0 && which == 0U);
        qcom_cam_pipeline_stop(&pipe, primary);
        assert(qcom_cam_pipeline_ready_buf(&pipe, primary, &which) < 0);
        assert_stream_parked(&hw, &pipe, primary);

        /* Reuse the same DMA pool and engine. A transient CCI error must not stick. */
        const QcomCamStreamState *live = &pipe.streams[peer];
        assert(qcom_cam_pipeline_attach_dma(&pipe, peer, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
        hw.cci_reset_timeout = 1U;
        assert(qcom_cam_pipeline_start(&pipe, peer) == QCOM_CAM_START_ERR_SENSOR);
        hw.cci_reset_timeout = 0U;
        assert(live->sensor_wr_err == CCI2_ERR_TIMEOUT && live->sensor_wr_ok == 0U);
        assert_stream_parked(&hw, &pipe, peer);

        assert(qcom_cam_pipeline_attach_dma(&pipe, peer, buf0, pa0, buf1, pa1, dma_sz, 1) == 0);
        assert(qcom_cam_pipeline_start(&pipe, peer) == 0);
        assert(pipe.shared_dma_owner == peer + 1U && pipe.sensors_awake == 1U && live->streaming == 1);
        assert(live->sensor_wr_err == 0U && live->sensor_wr_ok == start_count[peer]);
        assert(live->hw_frames == 0U && hw.vfe_cfg[lite] != 0U && hw.vfe_addr[lite] == (uint32_t)(pa0 >> 8));

        /* The failed stream must not consume the new owner's completion. */
        hw.csid_bd_st[lite] = CSID780_LITE_BUF_DONE_RDI(0U);
        ready = 1;
        assert(qcom_cam_pipeline_isr(&pipe, primary, &ready) == 0 && ready == 0);
        assert(qcom_cam_pipeline_isr(&pipe, peer, &ready) == 1 && ready == 1);
        assert(live->hw_frames == 1U && hw.vfe_addr[lite] == (uint32_t)(pa1 >> 8));
        qcom_cam_pipeline_stop(&pipe, peer);
        assert_stream_parked(&hw, &pipe, peer);
    }

    /* 8. Safe idle / wake for nuwa (4 resets, 5 LDO GPIOs, MCLK1..4 CBCRs) */
    qcom_cam_pipeline_idle(&pipe);
    assert(pipe.sensors_awake == 0U);
    for (uint32_t i = 0U; i < 4U; i++) assert(hw.tlmm_io[resets[i]] == 0U);
    for (uint32_t i = 0U; i < 5U; i++) assert(hw.tlmm_io[ldos[i]] == 0U);
    for (uint32_t m = 1U; m <= 4U; m++) assert((hw.mclk_cbcr_last[m] & 1U) == 0U);
    qcom_cam_pipeline_wake(&pipe);
    assert(pipe.sensors_awake == 1U);
    for (uint32_t i = 0U; i < 4U; i++) assert(hw.tlmm_io[resets[i]] == 2U);
    for (uint32_t i = 0U; i < 5U; i++) assert(hw.tlmm_io[ldos[i]] == 2U);
    for (uint32_t m = 1U; m <= 4U; m++) assert((hw.mclk_cbcr_last[m] & 1U) == 1U);
    qcom_cam_pipeline_idle(&pipe);

    free(buf0);
    free(buf1);
    printf("PASS cam_nuwa_board_host\n");
    return 0;
}
