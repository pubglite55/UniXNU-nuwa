/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamHw.h"

typedef struct {
    uint32_t reg[QCOM_CAM_REG_COUNT][0x200];
    uint32_t tlmm_ctl[256];
    uint32_t tlmm_io[256];
    uint32_t last_rcg_cfg[0x20000 / 4];
    uint32_t rcg_writes;
    uint32_t rsc_irqen_writes;
    uint32_t rsc_lock_cnt;
    uint32_t rsc_unlock_cnt;
    uint32_t rpmh_tx_cnt;
    uint32_t last_caddr;
    uint32_t bcm_data[3];
    uint32_t bcm_cnt;
    uint32_t csi3_cfg;
    uint32_t csi4_cfg;
    uint32_t mclk2_cfg;
    uint32_t mclk4_cfg;
    uint32_t mclk2_m, mclk2_n;
    uint32_t gcc_ahb_val;
    uint32_t gcc_hf_axi_disabled;
    uint32_t titan_collapsed;
    uint32_t core_ahb_disabled;
} FakeHw;

static uint32_t fake_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakeHw *h = (FakeHw *)ctx;
    if (region == QCOM_CAM_REG_APPS_RSC) {
        if (off == 0U) return 0x00030000U; /* DRV major 3 */
        if (off == 0x0D00U + 672U * 2U + 0x28U) return 1U; /* TCS2 idle */
        if (off == 0x0D00U + 672U * 2U + 0x40U) return (1U << 16); /* TCS2 CMD_STATUS_COMPL (no irq_enable!) */
        return 0U;
    }
    if (region == QCOM_CAM_REG_TLMM) {
        uint32_t g = off / 0x1000U;
        if (g == 104U || g == 208U || g == 209U) {
            return h->tlmm_ctl[g] | (1U << 11); /* egpio_present */
        }
        return (g < 256U) ? h->tlmm_ctl[g] : 0U;
    }
    if (region == QCOM_CAM_REG_CAMCC) {
        if (off == CAMCC_TITAN_TOP_GDSCR + 4U) return (1U << 16); /* power up complete */
        if (off == CAMCC_PLL0_BASE + CAMCC_PLL_MODE) return (1U << 31) | 0x05U;
        if (off == CAMCC_PLL2_BASE + CAMCC_PLL_MODE) return (1U << 31) | 0x07U;
        return 1U; /* CBCR CLK_ENABLE=1, CLK_OFF=0 */
    }
    if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_BCR) return 0U;
        if (off == SM8550_GCC_CAM_AHB_CBCR) return h->gcc_ahb_val ? h->gcc_ahb_val : 0x80000002U;
        return 0x00000001U;
    }
    (void)h;
    return 0U;
}

static void fake_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakeHw *h = (FakeHw *)ctx;
    if (region == QCOM_CAM_REG_APPS_RSC) {
        if (off == 0x0D00U) h->rsc_irqen_writes++;
        if (off == 0x0D00U + 672U * 2U + 0x38U) h->last_caddr = val;
        if (off == 0x0D00U + 672U * 2U + 0x3CU) {
            h->rpmh_tx_cnt++;
            if (h->last_caddr == 0x30000U + 14U * 0x100U && h->bcm_cnt < 3U) h->bcm_data[h->bcm_cnt++] = val;
            else if (h->last_caddr == 0x30000U + 15U * 0x100U && h->bcm_cnt < 3U) h->bcm_data[h->bcm_cnt++] = val;
            else if (h->last_caddr == 0x30000U + 16U * 0x100U && h->bcm_cnt < 3U) h->bcm_data[h->bcm_cnt++] = val;
        }
    } else if (region == QCOM_CAM_REG_TLMM) {
        uint32_t g = off / 0x1000U;
        uint32_t sub = off & 0xFFFU;
        if (g < 256U) {
            if (sub == 0U) h->tlmm_ctl[g] = val;
            else if (sub == 4U) h->tlmm_io[g] = val;
        }
    } else if (region == QCOM_CAM_REG_CAMCC) {
        if (off == CAMCC_CSI3PHYTIMER_RCGR + 4U) h->csi3_cfg = val;
        if (off == CAMCC_CSI4PHYTIMER_RCGR + 4U) h->csi4_cfg = val;
        if (off == CAMCC_MCLK2_RCGR + 4U) h->mclk2_cfg = val;
        if (off == CAMCC_MCLK4_RCGR + 4U) h->mclk4_cfg = val;
        if (off == CAMCC_MCLK2_RCGR + 8U) h->mclk2_m = val;
        if (off == CAMCC_MCLK2_RCGR + 16U) h->mclk2_n = val;
        if (off == CAMCC_TITAN_TOP_GDSCR && (val & 1U)) h->titan_collapsed++;
        if (off == CAMCC_CORE_AHB_CBCR && !(val & 1U)) h->core_ahb_disabled++;
        if (off < 0x20000U) { h->last_rcg_cfg[off / 4U] = val; h->rcg_writes++; }
    } else if (region == QCOM_CAM_REG_GCC) {
        if (off == SM8550_GCC_CAM_AHB_CBCR) h->gcc_ahb_val = val & ~0x80000000U;
        if (off == SM8550_GCC_CAM_HF_AXI_CBCR && !(val & 1U)) h->gcc_hf_axi_disabled++;
    }
}

static void fake_udelay(void *ctx, uint32_t us) { (void)ctx; (void)us; }
static void fake_msleep(void *ctx, uint32_t ms) { (void)ctx; (void)ms; }
static int  fake_lock(void *ctx) { ((FakeHw *)ctx)->rsc_lock_cnt++; return 1; }
static void fake_unlock(void *ctx) { ((FakeHw *)ctx)->rsc_unlock_cnt++; }

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v & 0xFFU); p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { put_le16(p, (uint16_t)v); put_le16(p + 2, (uint16_t)(v >> 16)); }

static void build_fake_cmd_db(uint8_t *db, uint32_t sz)
{
    memset(db, 0, sz);
    put_le32(db + 4U, 0x0C0330DBU);
    /* Slave 0: header table at offset 0, data at offset 0x400 */
    const char *names[] = {
        "xo.lvl", "mxc.lvl", "mmcx.lvl",
        "bobb2", "smpg4", "smpg6", "ldoe1", "ldoe3",
        "ldob4", "ldom2", "ldom4", "ldom5", "ldom1", "ldom3",
        "CN0", "MM0", "MM1",
    };
    const uint32_t n = (uint32_t)(sizeof(names) / sizeof(names[0]));
    put_le16(db + 8U + 0U, 1U);     /* slave id */
    put_le16(db + 8U + 2U, 0U);     /* heads off */
    put_le16(db + 8U + 4U, 0x400U); /* data off */
    put_le16(db + 8U + 6U, (uint16_t)n);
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
        } else {
            put_le16(ent + 20U, 0U);
            put_le16(ent + 22U, 0U);
        }
    }
}

int main(void)
{
    assert(qcom_cam_board_select(QCOM_CAM_BOARD_SHENG) == 0);
    uint8_t db[4096];
    build_fake_cmd_db(db, sizeof(db));

    /* 1. CMD-DB lookup & ARC hlvl */
    QcomCamRpmhRes res;
    assert(qcom_cam_cmd_db_find(db, sizeof(db), "mmcx.lvl", &res) == 1);
    assert(res.addr == 0x30200U && res.level_cnt == 3U);
    assert(qcom_cam_arc_hlvl(&res, 256U) == 2U);
    assert(qcom_cam_arc_hlvl(&res, 0x80U) == 1U);
    assert(qcom_cam_arc_hlvl(&res, 999U) == 2U);
    assert(qcom_cam_cmd_db_find(db, sizeof(db), "missing", &res) == 0);
    assert(qcom_cam_cmd_db_find(db, 16U, "xo.lvl", &res) == 0);

    /* 2. Full hardware bring-up */
    FakeHw hw;
    memset(&hw, 0, sizeof(hw));
    const QcomCamOps ops = { &hw, fake_rd, fake_wr, fake_udelay, fake_msleep, NULL, NULL, fake_lock, fake_unlock };
    QcomCamBringupState st;
    assert(qcom_cam_hw_power_up(&ops, db, sizeof(db), 2U, &st) == 0);
    assert((st.rpmh_mask & 0x07U) == 0x07U);      /* xo + mxc + mmcx */
    assert((st.rpmh_mask & 0x00073FFFU) == 0x00073FFFU); /* bits 0..2 ARC, 3..13 rails, 16..18 BCMs */
    assert(st.cci_clk_37m5 == 1U);
    assert(hw.rpmh_tx_cnt == 3U + 11U * 3U + 3U); /* exact RPMh transaction count */
    assert(hw.rsc_irqen_writes == 0U);            /* shared TCS 2 MUST NOT touch RSC_DRV_IRQ_ENABLE */
    assert(hw.rsc_lock_cnt == hw.rpmh_tx_cnt && hw.rsc_unlock_cnt == hw.rpmh_tx_cnt);
    /* Verify icc-sm8550.c / bcm-voter.c encodings: CN0 (one-hot keepalive), MM0 (BW), MM1 (one-hot) */
    assert(hw.bcm_cnt == 3U);
    assert(hw.bcm_data[0] == 0x60004001U);
    assert(hw.bcm_data[1] == 0x60800200U);
    assert(hw.bcm_data[2] == 0x60000001U);

    /* 3. Verify mainline-exact CSI3PHYTIMER (PLL0_EVEN/1.5 => src=2, hid=2) and CSI4PHYTIMER (PLL0_ODD/1 => src=3, hid=1) */
    assert(hw.csi3_cfg == ((2U << 8) | 2U));
    assert(hw.csi4_cfg == ((3U << 8) | 1U));
    assert(hw.mclk2_cfg == ((2U << 12) | (5U << 8) | 19U));
    assert(hw.mclk2_m == 1U);
    assert(hw.mclk2_n == ((~4U) & 0xFFU));
    assert(hw.mclk4_cfg == hw.mclk2_cfg);

    /* 4. Verify TLMM egpio_enable (bit 12) claimed for GPIO 104, 208, 209 + I2C pull-up (bit 13) on CCI */
    assert((hw.tlmm_ctl[SHENG_CAM_GPIO_MCLK4] & (1U << 12)) != 0U);
    assert((hw.tlmm_ctl[SHENG_CAM_GPIO_CCI1_1_SDA] & ((1U << 12) | (1U << 13))) == ((1U << 12) | (1U << 13)));
    assert((hw.tlmm_ctl[SHENG_CAM_GPIO_CCI1_1_SCL] & ((1U << 12) | (1U << 13))) == ((1U << 12) | (1U << 13)));
    assert((hw.tlmm_ctl[SHENG_CAM_GPIO_CCI0_1_SDA] & (1U << 13)) != 0U);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_REAR] == 2U);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_FRONT] == 2U);

    /* 5. Safe power-down MUST only assert resets LOW and gate MCLK2/4 */
    hw.gcc_hf_axi_disabled = 0U;
    hw.titan_collapsed = 0U;
    hw.core_ahb_disabled = 0U;
    qcom_cam_hw_power_down_safe(&ops);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_REAR] == 0U);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_FRONT] == 0U);
    assert(hw.gcc_hf_axi_disabled == 0U);
    assert(hw.titan_collapsed == 0U);
    assert(hw.core_ahb_disabled == 0U);

    qcom_cam_hw_wake_sensors(&ops);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_REAR] == 2U);
    assert(hw.tlmm_io[SHENG_CAM_GPIO_RST_FRONT] == 2U);

    /* 6. Refuse CAM_CC access if CMD-DB lacks mxc.lvl/mmcx.lvl */
    uint8_t bad_db[4096];
    memset(bad_db, 0, sizeof(bad_db));
    assert(qcom_cam_hw_power_up(&ops, bad_db, sizeof(bad_db), 1U, &st) == -1);
    assert(st.error == -1);

    printf("PASS cam_hw_host\n");
    return 0;
}
