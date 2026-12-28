/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamHw.c - SM8550 Camera Subsystem RPMh, GCC, CAMCC, PLL0/PLL2, RCG2, GDSC, and TLMM.
 *
 * Verified 1:1 against upstream Linux:
 *   - gcc-sm8550.c, camcc-sm8550.c, clk-alpha-pll.c, pinctrl-msm.c, rpmh-rsc.c, cmd-db.c.
 */
#include "QcomCamHw.h"

typedef struct QcomCamRailVote {
    const char *name;
    uint32_t    mv;
} QcomCamRailVote;

static inline uint16_t cam_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t cam_le32(const uint8_t *p)
{
    return (uint32_t)cam_le16(p) | ((uint32_t)cam_le16(p + 2) << 16);
}

static inline uint32_t rd32(const QcomCamOps *ops, uint32_t region, uint32_t off)
{
    return ops->rd32(ops->ctx, region, off);
}

static inline void wr32(const QcomCamOps *ops, uint32_t region, uint32_t off, uint32_t val)
{
    ops->wr32(ops->ctx, region, off, val);
}

static inline void uwait(const QcomCamOps *ops, uint32_t us)
{
    if (ops->udelay) ops->udelay(ops->ctx, us);
}

static inline void mwait(const QcomCamOps *ops, uint32_t ms)
{
    if (ops->msleep) ops->msleep(ops->ctx, ms);
    else if (ops->udelay) ops->udelay(ops->ctx, ms * 1000U);
}

uint32_t qcom_cam_mclk_rcgr_reg(uint8_t mclk_id)
{
    switch (mclk_id) {
    case 1U: return CAMCC_MCLK1_RCGR;
    case 2U: return CAMCC_MCLK2_RCGR;
    case 3U: return CAMCC_MCLK3_RCGR;
    case 4U: return CAMCC_MCLK4_RCGR;
    default: return 0U;
    }
}

uint32_t qcom_cam_mclk_cbcr_reg(uint8_t mclk_id)
{
    switch (mclk_id) {
    case 1U: return CAMCC_MCLK1_CBCR;
    case 2U: return CAMCC_MCLK2_CBCR;
    case 3U: return CAMCC_MCLK3_CBCR;
    case 4U: return CAMCC_MCLK4_CBCR;
    default: return 0U;
    }
}

int qcom_cam_cmd_db_find(const uint8_t *db, uint32_t sz, const char *name, QcomCamRpmhRes *out)
{
    if (!db || sz < 144U || cam_le32(db + 4U) != 0x0C0330DBU || !name || !out) return 0;

    uint8_t key[8] = {0};
    for (uint32_t i = 0; i < 8U && name[i]; i++) key[i] = (uint8_t)name[i];

    for (uint32_t s = 0; s < 8U; s++) {
        const uint8_t *slv = db + 8U + 16U * s;
        if (!cam_le16(slv)) break;
        const uint32_t heads = 144U + cam_le16(slv + 2U);
        const uint32_t data  = 144U + cam_le16(slv + 4U);
        const uint32_t cnt   = cam_le16(slv + 6U);
        if (heads + cnt * 24U > sz) return 0;

        for (uint32_t e = 0; e < cnt; e++) {
            const uint8_t *ent = db + heads + 24U * e;
            int eq = 1;
            for (uint32_t k = 0; k < 8U; k++) {
                if (ent[k] != key[k]) { eq = 0; break; }
            }
            if (!eq) continue;

            for (size_t z = 0; z < sizeof(*out); z++) ((uint8_t *)out)[z] = 0;
            out->addr = cam_le32(ent + 16U);
            const uint32_t dlen = cam_le16(ent + 20U);
            const uint32_t at   = data + cam_le16(ent + 22U);
            if (!out->addr || at + dlen > sz) return 0;

            for (uint32_t l = 0; l + 1U < dlen && out->level_cnt < 16U; l += 2U) {
                const uint16_t lv = cam_le16(db + at + l);
                if (out->level_cnt && !lv) break;
                out->levels[out->level_cnt++] = lv;
            }
            return 1;
        }
    }
    return 0;
}

uint32_t qcom_cam_arc_hlvl(const QcomCamRpmhRes *res, uint16_t min_vlvl)
{
    if (!res || res->level_cnt == 0U) return 1U;
    uint32_t best = 0U;
    for (uint32_t i = 0; i < res->level_cnt; i++) {
        if (res->levels[i] == 0U && i > 0U) break;
        best = i;
        if (res->levels[i] >= min_vlvl) return i;
    }
    return best;
}

int qcom_cam_rpmh_send_tcs(const QcomCamOps *ops, uint32_t tcs_idx, uint32_t addr, uint32_t data)
{
    if (!ops) return 0;
    if (ops->rpmh_send) return ops->rpmh_send(ops->ctx, addr, data);

    int locked = 0;
    if (ops->smmu_lock) {
        if (!ops->smmu_lock(ops->ctx)) return 0;
        locked = 1;
    }

    int acked = 0;
    const uint32_t drv_major = (rd32(ops, QCOM_CAM_REG_APPS_RSC, 0U) >> 16) & 0xFFU;
    const uint32_t tcs_bit   = (1U << (tcs_idx & 31U));
    const uint32_t top       = 0x0D00U;
    const uint32_t base      = top + 672U * tcs_idx;
    const uint32_t irqst     = 0x04U;
    const uint32_t irqclr    = 0x08U;
    const uint32_t wait      = (drv_major >= 3U) ? 0x20U : 0x10U;
    const uint32_t ctrl      = (drv_major >= 3U) ? 0x24U : 0x14U;
    const uint32_t stat      = (drv_major >= 3U) ? 0x28U : 0x18U;
    const uint32_t cmden     = (drv_major >= 3U) ? 0x2CU : 0x1CU;
    const uint32_t msgid     = (drv_major >= 3U) ? 0x34U : 0x30U;
    const uint32_t caddr     = (drv_major >= 3U) ? 0x38U : 0x34U;
    const uint32_t cdata     = (drv_major >= 3U) ? 0x3CU : 0x38U;
    const uint32_t cstat     = cdata + 4U;

    for (uint32_t i = 0; i < 200U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_APPS_RSC, base + stat) & 1U) != 0U) break;
        uwait(ops, 50U);
    }
    if ((rd32(ops, QCOM_CAM_REG_APPS_RSC, base + stat) & 1U) == 0U) goto out;

    /* Do NOT enable RSC_DRV_IRQ_ENABLE bit for shared TCS 2 (SPI 5 only services TCS 1;
     * enabling bit 2 would cause an unhandled level-IRQ storm). Poll irq_status OR
     * CONTROLLER_IDLE + CMD_STATUS_COMPL (BIT(16) at cmd_data + 4) per Linux rpmh-rsc.c. */
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, 0U);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, top + irqclr, tcs_bit);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + cmden, 0U);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + msgid, 8U | (1U << 8) | (1U << 16));
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + caddr, addr);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + cdata, data);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + wait, 1U);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + cmden, 1U);

    /* rpmh-rsc write_tcs_reg_sync trigger sequence */
    uint32_t c = rd32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl);
    c &= ~(1U << 24); wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, c); (void)rd32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl);
    c &= ~(1U << 16); wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, c); (void)rd32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl);
    c |=  (1U << 16); wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, c); (void)rd32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl);
    c |=  (1U << 24); wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, c); (void)rd32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl);

    for (uint32_t i = 0; i < 1000U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_APPS_RSC, top + irqst) & tcs_bit) != 0U) { acked = 1; break; }
        if ((rd32(ops, QCOM_CAM_REG_APPS_RSC, base + stat) & 1U) != 0U &&
            (rd32(ops, QCOM_CAM_REG_APPS_RSC, base + cstat) & (1U << 16)) != 0U) {
            acked = 1;
            break;
        }
        uwait(ops, 20U);
    }
    wr32(ops, QCOM_CAM_REG_APPS_RSC, top + irqclr, tcs_bit);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + ctrl, 0U);
    wr32(ops, QCOM_CAM_REG_APPS_RSC, base + cmden, 0U);

out:
    if (locked && ops->smmu_unlock) ops->smmu_unlock(ops->ctx);
    return acked;
}

int qcom_cam_vote_rails(const QcomCamOps *ops, const uint8_t *cmd_db, uint32_t db_sz,
                        uint32_t tcs_idx, QcomCamBringupState *st)
{
    if (!ops || !cmd_db || !st) return -1;

    static const QcomCamRailVote kShengRails[] QCOM_CAM_RO_DATA = {
        { "bobb2", 3296U }, /* parent of ldom3 (OV32D40 AVDD) & ldom4 (S5KJN1 AVDD) */
        { "smpg4", 1350U }, /* parent of ldom1 / ldom2 */
        { "smpg6", 1900U }, /* parent of ldom5 */
        { "ldoe1",  880U }, /* CSIPHY 0.88 V */
        { "ldoe3", 1200U }, /* CSIPLL 1.2 V */
        { "ldob4", 1800U }, /* S5KJN1 VDDIO */
        { "ldom2", 1080U }, /* S5KJN1 VDDD */
        { "ldom4", 2800U }, /* S5KJN1 VDDA */
        { "ldom5", 1800U }, /* OV32D40 VDDIO */
        { "ldom1", 1200U }, /* OV32D40 DVDD */
        { "ldom3", 2800U }, /* OV32D40 AVDD */
    };
    /* nuwa-sm8550-camera-sensor.dtsi rail set:
     * L5M/ldom5 1.8V VIO, L1M/ldom1 1.104V front VDDD, L2M/ldom2 1.056V wide VDDD,
     * L3M/ldom3 2.8V front AVDD, L4M/ldom4 2.8V ultra VAF, L1C/ldoc1 1.056V ultra VDDD,
     * L2C/ldoc2 1.056V tele VDDD, L14B/ldob14 3.104V wide VAF, L16B/ldob16 3.104V tele VAF,
     * BOB2/bobb2 3.104V, CSIPHY LDOE1 0.88V / LDOE3 1.2V. */
    static const QcomCamRailVote kNuwaRails[] QCOM_CAM_RO_DATA = {
        { "bobb2", 3104U },
        { "smpg4", 1350U },
        { "smpg6", 1900U },
        { "ldoe1",  880U },
        { "ldoe3", 1200U },
        { "ldom5", 1800U },
        { "ldom2", 1056U },
        { "ldom1", 1104U },
        { "ldom3", 2800U },
        { "ldom4", 2800U },
        { "ldoc1", 1056U },
        { "ldoc2", 1056U },
        { "ldob14", 3104U },
        { "ldob16", 3104U },
    };
    const QcomCamRailVote *kRails;
    uint32_t rail_cnt;
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        kRails = kNuwaRails;
        rail_cnt = (uint32_t)(sizeof(kNuwaRails) / sizeof(kNuwaRails[0]));
    } else {
        kRails = kShengRails;
        rail_cnt = (uint32_t)(sizeof(kShengRails) / sizeof(kShengRails[0]));
    }
    static const struct { const char *name; uint32_t vote_x; uint32_t vote_y; } kBcms[3] = {
        /* icc-sm8550.c / bcm-voter.c: CN0 (enable_mask=1, keepalive), MM0 (BW), MM1 (enable_mask=1). */
        { "CN0", 0x0001U, 0x0001U },
        /* Shared MNOC_HF: never undercut the DPU9 120 Hz floor, including
         * while camera is idle. The idle path only releases MM1. */
        { "MM0", 0x0400U, 0x0400U },
        { "MM1", 0x0000U, 0x0001U },
    };

    QcomCamRpmhRes res;

    if (qcom_cam_cmd_db_find(cmd_db, db_sz, "xo.lvl", &res)) {
        const uint32_t hl = qcom_cam_arc_hlvl(&res, 0x80U);
        if (qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr, hl)) st->rpmh_mask |= (1U << 0);
    }
    if (qcom_cam_cmd_db_find(cmd_db, db_sz, "mxc.lvl", &res)) {
        const uint32_t hl = qcom_cam_arc_hlvl(&res, 256U);
        st->mxc_vlvl = hl;
        if (hl && qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr, hl)) st->rpmh_mask |= (1U << 1);
    }
    if (qcom_cam_cmd_db_find(cmd_db, db_sz, "mmcx.lvl", &res)) {
        const uint32_t hl = qcom_cam_arc_hlvl(&res, 256U);
        st->mmcx_vlvl = hl;
        if (hl && qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr, hl)) st->rpmh_mask |= (1U << 2);
    }

    for (uint32_t i = 0; i < rail_cnt; i++) {
        if (!qcom_cam_cmd_db_find(cmd_db, db_sz, kRails[i].name, &res)) continue;
        (void)qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr + 8U, 7U);       /* HPM */
        (void)qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr,      kRails[i].mv);
        if (qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr + 4U, 1U)) {      /* ENABLE */
            st->rpmh_mask |= (1U << (3U + i));
        }
    }

    const uint32_t bcm_bit_base = (3U + rail_cnt > 16U) ? (3U + rail_cnt) : 16U;
    for (uint32_t i = 0; i < 3U; i++) {
        if (qcom_cam_cmd_db_find(cmd_db, db_sz, kBcms[i].name, &res)) {
            const uint32_t data = (1U << 30) | (1U << 29) |
                                  ((kBcms[i].vote_x & 0x3FFFU) << 14) |
                                  (kBcms[i].vote_y & 0x3FFFU);
            if (qcom_cam_rpmh_send_tcs(ops, tcs_idx, res.addr, data)) {
                st->rpmh_mask |= (1U << (bcm_bit_base + i));
            }
        }
    }

    mwait(ops, 10U);
    return ((st->rpmh_mask & 0x06U) == 0x06U) ? 0 : -2;
}

uint32_t qcom_cam_enable_cbcr_hwcg(const QcomCamOps *ops, uint32_t region, uint32_t off)
{
    /* Preserve HW_CTL (bit 1) on HWCG-gated branches (gcc-sm8550.c). */
    uint32_t v = rd32(ops, region, off);
    wr32(ops, region, off, v | 1U);
    if (v & 2U) return rd32(ops, region, off);
    for (uint32_t i = 0; i < 200U; i++) {
        v = rd32(ops, region, off);
        if ((v & 0x80000000U) == 0U) break;
        uwait(ops, 10U);
    }
    return v;
}

uint32_t qcom_cam_enable_cbcr(const QcomCamOps *ops, uint32_t region, uint32_t off)
{
    uint32_t v = rd32(ops, region, off);
    wr32(ops, region, off, v | 1U);
    for (uint32_t i = 0; i < 200U; i++) {
        v = rd32(ops, region, off);
        if ((v & 0x80000000U) == 0U) break;
        uwait(ops, 10U);
    }
    return v;
}

void qcom_cam_disable_cbcr(const QcomCamOps *ops, uint32_t region, uint32_t off)
{
    const uint32_t v = rd32(ops, region, off);
    wr32(ops, region, off, v & ~1U);
}

void qcom_cam_rcg2_set(const QcomCamOps *ops, uint32_t cmd_off, uint32_t src,
                       uint32_t hid, uint32_t m, uint32_t n)
{
    /* clk_rcg2_shared_ops: ROOT_EN -> wait ROOT_OFF=0 -> CFG (+MND) -> UPDATE -> clear ROOT_EN */
    wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off, rd32(ops, QCOM_CAM_REG_CAMCC, cmd_off) | 2U);
    for (uint32_t i = 0; i < 200U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_CAMCC, cmd_off) & 0x80000000U) == 0U) break;
        uwait(ops, 5U);
    }
    uint32_t cfg = (src << 8) | (hid & 0x1FU);
    if (n != 0U) {
        cfg |= (2U << 12); /* dual-edge MND mode */
        wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x08U, m & 0xFFU);
        wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x0CU, (~(n - m)) & 0xFFU);
        wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x10U, (~n) & 0xFFU);
    }
    wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x04U, cfg);
    wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x00U, rd32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x00U) | 1U);
    for (uint32_t i = 0; i < 200U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_CAMCC, cmd_off + 0x00U) & 1U) == 0U) break;
        uwait(ops, 5U);
    }
    wr32(ops, QCOM_CAM_REG_CAMCC, cmd_off, rd32(ops, QCOM_CAM_REG_CAMCC, cmd_off) & ~2U);
}

uint32_t qcom_cam_enable_pll0_lucid_ole(const QcomCamOps *ops)
{
    /* camcc-sm8550.c cam_cc_pll0_config: 1200 MHz MAIN, 600 MHz EVEN, 400 MHz ODD */
    const uint32_t b = CAMCC_PLL0_BASE;
    const uint32_t mode = rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE);
    if ((mode & (1U << 31)) != 0U && (mode & 1U) != 0U) return mode;

    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_OPMODE, 0U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE, mode & ~1U);
    /* Lucid OLE TRION_PLL_CAL_VAL = 0x44 in bits 23:16 and 31:24 of L_VAL */
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_L_VAL,       0x3EU | (0x44U << 16) | (0x44U << 24));
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_ALPHA_VAL,   0x8000U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_USER_CTL,    0x00008400U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_USER_CTL_U,  0x00000005U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_CONFIG_CTL,  0x20485699U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_CONFIG_CTL_U, 0x00182261U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_CONFIG_CTL_U1, 0x82AA299CU);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_TEST_CTL_U,  0x00000003U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_TEST_CTL_U1, 0x00009000U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_TEST_CTL_U2, 0x00000034U);

    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE,
         rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE) | 0x04U); /* RESET_N */
    uwait(ops, 10U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_OPMODE, 1U); /* RUN */
    for (uint32_t i = 0; i < 1500U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE) & (1U << 31)) != 0U) break;
        uwait(ops, 1U);
    }
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_USER_CTL,
         rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_USER_CTL) | 0x07U); /* MAIN|EVEN|ODD */
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE,
         rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE) | 0x01U); /* OUTCTRL */
    return rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE);
}

uint32_t qcom_cam_enable_pll2_rivian_evo(const QcomCamOps *ops)
{
    /* camcc-sm8550.c cam_cc_pll2_config: 960 MHz MAIN for 24 MHz MCLK */
    const uint32_t b = CAMCC_PLL2_BASE;
    const uint32_t mode = rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE);
    if ((mode & (1U << 31)) != 0U && (mode & 7U) == 7U) return mode;

    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_OPMODE, 0U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE, mode & ~7U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_L_VAL,        0x32U); /* 50 * 19.2 = 960 MHz */
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_USER_CTL,     0x00000000U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_USER_CTL_U,   0x00100000U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_CONFIG_CTL,   0x10000030U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_CONFIG_CTL_U, 0x80890263U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_CONFIG_CTL_U1, 0x00000217U);

    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE, 0x00000006U); /* BYPASSNL | RESET_N */
    uwait(ops, 10U);
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_OPMODE, 1U); /* RUN */
    for (uint32_t i = 0; i < 500U; i++) {
        if ((rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE) & (1U << 31)) != 0U) break;
        uwait(ops, 10U);
    }
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_USER_CTL,
         rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_RIV_USER_CTL) | 0x01U); /* MAIN_OUT */
    wr32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE,
         rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE) | 0x01U); /* OUTCTRL */
    return rd32(ops, QCOM_CAM_REG_CAMCC, b + CAMCC_PLL_MODE);
}

void qcom_cam_tlmm_cfg(const QcomCamOps *ops, uint32_t gpio, uint32_t func, uint32_t drv_ma,
                       uint32_t pull, int is_out, int out_val, int i2c_pull)
{
    const uint32_t off = gpio * 0x1000U;
    const uint32_t old = rd32(ops, QCOM_CAM_REG_TLMM, off + 0U);
    const uint32_t drv = (drv_ma >= 16U) ? 7U : ((drv_ma >= 4U) ? 1U : 0U);
    uint32_t ctl = (pull & 3U) | ((func & 0xFU) << 2) | ((drv & 7U) << 6) | (is_out ? (1U << 9) : 0U);
    /* pinctrl-msm.c: bit 13 = 2.2 kOhm I2C strong pull-up; claim egpio_enable (bit 12) when
     * egpio_present (bit 11) is set (e.g. GPIO 104 AON MCLK4, GPIO 208/209 AON CCI). */
    if (i2c_pull) ctl |= (1U << 13);
    if (old & (1U << 11)) ctl |= (1U << 12);
    if (is_out) wr32(ops, QCOM_CAM_REG_TLMM, off + 4U, out_val ? 2U : 0U);
    wr32(ops, QCOM_CAM_REG_TLMM, off + 0U, ctl);
}

int qcom_cam_hw_power_up(const QcomCamOps *ops, const uint8_t *cmd_db, uint32_t db_sz,
                         uint32_t tcs_idx, QcomCamBringupState *st)
{
    if (!ops || !cmd_db || !st) return -1;
    for (size_t i = 0; i < sizeof(*st); i++) ((uint8_t *)st)[i] = 0;

    /* Step 1: RPMh ARC (xo, mxc, mmcx), VRM rails, and CAMNOC BCM votes. */
    if (qcom_cam_vote_rails(ops, cmd_db, db_sz, tcs_idx, st) != 0) {
        st->error = -1; /* Refuse to touch CAM_CC without acked MXC + MMCX */
        return -1;
    }

    /* Step 2: GCC camera BCR + HWCG clocks (gcc-sm8550.c). */
    st->gcc_bcr = rd32(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_BCR);
    if (st->gcc_bcr & 1U) {
        wr32(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_BCR, st->gcc_bcr & ~1U);
        uwait(ops, 10U);
        st->gcc_bcr = rd32(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_BCR);
    }
    st->gcc_ahb    = qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_AHB_CBCR);
    st->gcc_xo     = qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_XO_CBCR);
    (void)qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_NRT_AHB_CBCR);
    (void)qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_RT_AHB_CBCR);
    st->gcc_hf_axi = qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_HF_AXI_CBCR);
    (void)qcom_cam_enable_cbcr_hwcg(ops, QCOM_CAM_REG_GCC, SM8550_GCC_CAM_SF_AXI_CBCR);
    if ((st->gcc_ahb & 1U) == 0U) {
        st->error = -2;
        return -2;
    }

    /* Step 3: CAM_CC critical CBCRs, TITAN_TOP_GDSC, PLL0/PLL2, RCGs, and branch clocks. */
    wr32(ops, QCOM_CAM_REG_CAMCC, CAMCC_GDSC_CLK_CBCR,
         rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_GDSC_CLK_CBCR) | 1U);
    wr32(ops, QCOM_CAM_REG_CAMCC, CAMCC_SLEEP_CLK_CBCR,
         rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_SLEEP_CLK_CBCR) | 1U);

    uint32_t gd = rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR);
    const uint32_t wait_mask = (0xFU << 20) | (0xFU << 16) | (0xFU << 12);
    gd = (gd & ~(0x6U | wait_mask)) | (2U << 20) | (2U << 16) | (0xFU << 12);
    wr32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR, gd & ~1U); /* clear SW_COLLAPSE */
    uint32_t gcfg = 0U;
    for (uint32_t i = 0; i < 2000U; i++) {
        gcfg = rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR + 4U);
        if (gcfg & (1U << 16)) break; /* GDSC_POWER_UP_COMPLETE */
        uwait(ops, 1U);
    }
    uwait(ops, 2U);
    wr32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR,
         rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR) | (1U << 11)); /* RETAIN_FF_ENABLE */
    st->titan_gdscr = rd32(ops, QCOM_CAM_REG_CAMCC, CAMCC_TITAN_TOP_GDSCR);
    st->titan_cfg   = gcfg;
    if ((gcfg & (1U << 16)) == 0U && (st->titan_gdscr & 0x80000000U) == 0U) {
        st->error = -3;
        return -3;
    }

    st->pll0_mode = qcom_cam_enable_pll0_lucid_ole(ops);
    st->pll2_mode = qcom_cam_enable_pll2_rivian_evo(ops);
    const uint32_t pll0_ok = ((st->pll0_mode & (1U << 31)) != 0U) ? 1U : 0U;
    const uint32_t pll2_ok = ((st->pll2_mode & (1U << 31)) != 0U) ? 1U : 0U;
    st->cci_clk_37m5 = pll0_ok;

    qcom_cam_rcg2_set(ops, CAMCC_XO_RCGR, 0U, 1U, 0U, 0U);
    if (pll0_ok) {
        qcom_cam_rcg2_set(ops, CAMCC_SLOW_AHB_RCGR,      2U, 14U, 0U, 0U); /* 80 MHz = 600 / 7.5 */
        qcom_cam_rcg2_set(ops, CAMCC_FAST_AHB_RCGR,      2U,  3U, 0U, 0U); /* 300 MHz = 600 / 2 */
        qcom_cam_rcg2_set(ops, CAMCC_CAMNOC_AXI_RCGR,    2U,  3U, 0U, 0U); /* 300 MHz = 600 / 2 */
        qcom_cam_rcg2_set(ops, CAMCC_CCI0_RCGR,          2U, 31U, 0U, 0U); /* 37.5 MHz = 600 / 16 */
        qcom_cam_rcg2_set(ops, CAMCC_CCI1_RCGR,          2U, 31U, 0U, 0U); /* 37.5 MHz = 600 / 16 */
        qcom_cam_rcg2_set(ops, CAMCC_CPHY_RX_RCGR,       1U,  5U, 0U, 0U); /* 400 MHz = 1200 / 3 */
        qcom_cam_rcg2_set(ops, CAMCC_CSID_RCGR,          1U,  5U, 0U, 0U); /* 400 MHz = 1200 / 3 */
        qcom_cam_rcg2_set(ops, CAMCC_IFE_LITE_RCGR,      1U,  5U, 0U, 0U); /* 400 MHz = 1200 / 3 */
        qcom_cam_rcg2_set(ops, CAMCC_IFE_LITE_CSID_RCGR, 1U,  5U, 0U, 0U); /* 400 MHz = 1200 / 3 */
        /* camcc-sm8550.c: CSI3PHYTIMER uses ftbl_cam_cc_csi0phytimer_clk_src (PLL0_EVEN/1.5 = 400 MHz). */
        qcom_cam_rcg2_set(ops, CAMCC_CSI3PHYTIMER_RCGR,  2U,  2U, 0U, 0U);
        /* camcc-sm8550.c: CSI4PHYTIMER uses ftbl_cam_cc_csi4phytimer_clk_src (PLL0_ODD/1 = 400 MHz). */
        qcom_cam_rcg2_set(ops, CAMCC_CSI4PHYTIMER_RCGR,  3U,  1U, 0U, 0U);
        if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
            /* Same ftbls as CSI3/CSI4: CSI2 = PLL0_EVEN/1.5, CSI5 = PLL0_ODD/1. */
            qcom_cam_rcg2_set(ops, CAMCC_CSI2PHYTIMER_RCGR, 2U, 2U, 0U, 0U);
            qcom_cam_rcg2_set(ops, CAMCC_CSI5PHYTIMER_RCGR, 3U, 1U, 0U, 0U);
        }
    } else {
        qcom_cam_rcg2_set(ops, CAMCC_SLOW_AHB_RCGR,      0U,  1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_FAST_AHB_RCGR,      0U,  1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_CAMNOC_AXI_RCGR,    0U,  1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_CCI0_RCGR,          0U,  1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_CCI1_RCGR,          0U,  1U, 0U, 0U);
    }

    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        /* nuwa DTBO clock-rates = <19200000>: MCLK1..4 from BI_TCXO src 0, hid 1. */
        qcom_cam_rcg2_set(ops, CAMCC_MCLK1_RCGR, 0U, 1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_MCLK2_RCGR, 0U, 1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_MCLK3_RCGR, 0U, 1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_MCLK4_RCGR, 0U, 1U, 0U, 0U);
    } else if (pll2_ok) {
        qcom_cam_rcg2_set(ops, CAMCC_MCLK2_RCGR, 5U, 19U, 1U, 4U); /* 24.000 MHz */
        qcom_cam_rcg2_set(ops, CAMCC_MCLK4_RCGR, 5U, 19U, 1U, 4U); /* 24.000 MHz */
    } else {
        qcom_cam_rcg2_set(ops, CAMCC_MCLK2_RCGR, 0U, 1U, 0U, 0U);
        qcom_cam_rcg2_set(ops, CAMCC_MCLK4_RCGR, 0U, 1U, 0U, 0U);
    }

    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CORE_AHB_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CAMNOC_XO_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CAMNOC_DCD_XO_CBCR);
    st->cpas_ahb      = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CPAS_AHB_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CPAS_FAST_AHB_CBCR);
    st->camnoc_axi    = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CAMNOC_AXI_CBCR);
    st->cci0_cbcr     = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CCI0_CBCR);
    st->cci1_cbcr     = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CCI1_CBCR);
    st->csid_cbcr     = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSID_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSID_CSIPHY_RX_CBCR);
    st->ife_lite_cbcr = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_IFE_LITE_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CPAS_IFE_LITE_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_IFE_LITE_CSID_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_IFE_LITE_CPHY_RX_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_IFE_LITE_AHB_CBCR);
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        /* MCLK1..4 stay gated until per-sensor power; CSIPHY2..5 + their timers enabled now. */
        st->mclk1_cbcr    = 0U;
        st->mclk2_cbcr    = 0U;
        st->mclk3_cbcr    = 0U;
        st->mclk4_cbcr    = 0U;
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI2PHYTIMER_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI3PHYTIMER_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI4PHYTIMER_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI5PHYTIMER_CBCR);
        st->csiphy2_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY2_CBCR);
        st->csiphy3_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY3_CBCR);
        st->csiphy4_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY4_CBCR);
        st->csiphy5_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY5_CBCR);
    } else {
        st->mclk2_cbcr    = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK2_CBCR);
        st->mclk4_cbcr    = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK4_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI3PHYTIMER_CBCR);
        st->csiphy3_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY3_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSI4PHYTIMER_CBCR);
        st->csiphy4_cbcr  = qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_CSIPHY4_CBCR);
    }

    /* Step 4: TLMM pinmux. */
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        const uint32_t resets[4] = {
            NUWA_CAM_GPIO_RST_WIDE, NUWA_CAM_GPIO_RST_TELE,
            NUWA_CAM_GPIO_RST_ULTRA, NUWA_CAM_GPIO_RST_FRONT
        };
        const uint32_t ldos[5] = {
            NUWA_CAM_GPIO_AVDD_WIDE1, NUWA_CAM_GPIO_AVDD_WIDE2, NUWA_CAM_GPIO_VAF_WIDE,
            NUWA_CAM_GPIO_AVDD_TELE, NUWA_CAM_GPIO_AVDD_ULTRA
        };
        const uint32_t cci_sda[4] = {
            NUWA_CAM_GPIO_CCI0_0_SDA, NUWA_CAM_GPIO_CCI0_1_SDA,
            NUWA_CAM_GPIO_CCI1_0_SDA, NUWA_CAM_GPIO_CCI1_1_SDA
        };
        const uint32_t cci_scl[4] = {
            NUWA_CAM_GPIO_CCI0_0_SCL, NUWA_CAM_GPIO_CCI0_1_SCL,
            NUWA_CAM_GPIO_CCI1_0_SCL, NUWA_CAM_GPIO_CCI1_1_SCL
        };
        for (uint32_t i = 0U; i < 4U; i++) qcom_cam_tlmm_cfg(ops, resets[i], 0U, 2U, 0U, 1, 0, 0);
        for (uint32_t i = 0U; i < 5U; i++) qcom_cam_tlmm_cfg(ops, ldos[i], 0U, 2U, 0U, 1, 0, 0);
        mwait(ops, 5U);
        qcom_cam_tlmm_cfg(ops, NUWA_CAM_GPIO_MCLK1, 1U, 4U, 0U, 0, 0, 0);
        qcom_cam_tlmm_cfg(ops, NUWA_CAM_GPIO_MCLK2, 1U, 2U, 0U, 0, 0, 0);
        qcom_cam_tlmm_cfg(ops, NUWA_CAM_GPIO_MCLK3, 1U, 4U, 0U, 0, 0, 0);
        qcom_cam_tlmm_cfg(ops, NUWA_CAM_GPIO_MCLK4, 1U, 4U, 0U, 0, 0, 0);
        for (uint32_t i = 0U; i < 4U; i++) {
            qcom_cam_tlmm_cfg(ops, cci_sda[i], 1U, 2U, 0U, 0, 0, 1);
            qcom_cam_tlmm_cfg(ops, cci_scl[i], 1U, 2U, 0U, 0, 0, 1);
        }
        mwait(ops, 10U);
        st->gpio208_ctl = rd32(ops, QCOM_CAM_REG_TLMM, NUWA_CAM_GPIO_CCI1_1_SDA * 0x1000U);
        st->gpio209_ctl = rd32(ops, QCOM_CAM_REG_TLMM, NUWA_CAM_GPIO_CCI1_1_SCL * 0x1000U);
        mwait(ops, 20U);
        /* Sensors remain parked (RESET_N low, LDO GPIOs low, MCLK branches gated)
         * until qcom_cam_sensor_power() enables one sensor at a time. */
        return 0;
    }

    /* sheng reference: hold resets LOW, wait 5 ms after rails, mux MCLK2/4 & CCI0_1/CCI1_1,
     * wait 10 ms after MCLK enable, release resets HIGH, wait 20 ms before sensor chip-ID read). */
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_REAR,  0U, 2U, 0U, 1, 0, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_FRONT, 0U, 2U, 0U, 1, 0, 0);
    mwait(ops, 5U);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_MCLK2,     1U, 4U, 0U, 0, 0, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_MCLK4,     1U, 4U, 0U, 0, 0, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_CCI0_1_SDA, 1U, 2U, 3U, 0, 0, 1);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_CCI0_1_SCL, 1U, 2U, 3U, 0, 0, 1);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_CCI1_1_SDA, 1U, 2U, 3U, 0, 0, 1);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_CCI1_1_SCL, 1U, 2U, 3U, 0, 0, 1);
    mwait(ops, 10U);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_REAR,  0U, 2U, 0U, 1, 1, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_FRONT, 0U, 2U, 0U, 1, 1, 0);
    st->gpio208_ctl = rd32(ops, QCOM_CAM_REG_TLMM, SHENG_CAM_GPIO_CCI1_1_SDA * 0x1000U);
    st->gpio209_ctl = rd32(ops, QCOM_CAM_REG_TLMM, SHENG_CAM_GPIO_CCI1_1_SCL * 0x1000U);
    mwait(ops, 20U);
    return 0;
}

/*
 * Safe idle power-down: assert sensor RESET_N LOW and gate ONLY external MCLK2/MCLK4 outputs.
 * Never disable CORE_AHB/GDSC_CLK/SLEEP_CLK, park active PLLs, collapse TITAN_TOP_GDSC, or gate
 * GCC_CAM_HF_AXI/XO on SM8550, which can trigger an immediate MMNOC/NoC hardware reset.
 */
void qcom_cam_hw_power_down_safe(const QcomCamOps *ops)
{
    if (!ops) return;
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        const uint32_t resets[4] = {
            NUWA_CAM_GPIO_RST_WIDE, NUWA_CAM_GPIO_RST_TELE,
            NUWA_CAM_GPIO_RST_ULTRA, NUWA_CAM_GPIO_RST_FRONT
        };
        const uint32_t ldos[5] = {
            NUWA_CAM_GPIO_AVDD_WIDE1, NUWA_CAM_GPIO_AVDD_WIDE2, NUWA_CAM_GPIO_VAF_WIDE,
            NUWA_CAM_GPIO_AVDD_TELE, NUWA_CAM_GPIO_AVDD_ULTRA
        };
        for (uint32_t i = 0U; i < 4U; i++) qcom_cam_tlmm_cfg(ops, resets[i], 0U, 2U, 0U, 1, 0, 0);
        qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK1_CBCR);
        qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK2_CBCR);
        qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK3_CBCR);
        qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK4_CBCR);
        for (uint32_t i = 0U; i < 5U; i++) qcom_cam_tlmm_cfg(ops, ldos[i], 0U, 2U, 0U, 1, 0, 0);
        return;
    }
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_REAR,  0U, 2U, 0U, 1, 0, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_FRONT, 0U, 2U, 0U, 1, 0, 0);
    qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK2_CBCR);
    qcom_cam_disable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK4_CBCR);
}

void qcom_cam_hw_wake_sensors(const QcomCamOps *ops)
{
    if (!ops) return;
    if (qcom_cam_board_is(QCOM_CAM_BOARD_NUWA)) {
        const uint32_t resets[4] = {
            NUWA_CAM_GPIO_RST_WIDE, NUWA_CAM_GPIO_RST_TELE,
            NUWA_CAM_GPIO_RST_ULTRA, NUWA_CAM_GPIO_RST_FRONT
        };
        const uint32_t ldos[5] = {
            NUWA_CAM_GPIO_AVDD_WIDE1, NUWA_CAM_GPIO_AVDD_WIDE2, NUWA_CAM_GPIO_VAF_WIDE,
            NUWA_CAM_GPIO_AVDD_TELE, NUWA_CAM_GPIO_AVDD_ULTRA
        };
        for (uint32_t i = 0U; i < 5U; i++) qcom_cam_tlmm_cfg(ops, ldos[i], 0U, 2U, 0U, 1, 1, 0);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK1_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK2_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK3_CBCR);
        (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK4_CBCR);
        mwait(ops, 10U);
        for (uint32_t i = 0U; i < 4U; i++) qcom_cam_tlmm_cfg(ops, resets[i], 0U, 2U, 0U, 1, 1, 0);
        mwait(ops, 20U);
        return;
    }
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK2_CBCR);
    (void)qcom_cam_enable_cbcr(ops, QCOM_CAM_REG_CAMCC, CAMCC_MCLK4_CBCR);
    mwait(ops, 10U);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_REAR,  0U, 2U, 0U, 1, 1, 0);
    qcom_cam_tlmm_cfg(ops, SHENG_CAM_GPIO_RST_FRONT, 0U, 2U, 0U, 1, 1, 0);
    mwait(ops, 20U);
}
