/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamCsiphy.c - SM8550 CSIPHY 3PH Gen2 (1.0) sequence and 100-entry lane register table.
 *
 * The legacy sheng table follows mainline CAMSS. Nuwa uses kalama v2.1.2.
 */
#include "QcomCamCsiphy.h"

static const QcomCamCsiphyReg kCsiphySm8550Regs[100] QCOM_CAM_RO_DATA = {
    { 0x0E90U, 0x0FU, 0x00U, 0U }, { 0x0E98U, 0x08U, 0x00U, 0U }, { 0x0E94U, 0x07U, 0x01U, 0U },
    { 0x00A0U, 0x00U, 0x00U, 0U }, { 0x0090U, 0x0FU, 0x00U, 0U }, { 0x0098U, 0x08U, 0x00U, 0U },
    { 0x0094U, 0x07U, 0x01U, 0U }, { 0x0494U, 0x00U, 0x00U, 0U }, { 0x04A0U, 0x00U, 0x00U, 0U },
    { 0x0490U, 0x0FU, 0x00U, 0U }, { 0x0498U, 0x08U, 0x00U, 0U }, { 0x0494U, 0x07U, 0x01U, 0U },
    { 0x0894U, 0x00U, 0x00U, 0U }, { 0x08A0U, 0x00U, 0x00U, 0U }, { 0x0890U, 0x0FU, 0x00U, 0U },
    { 0x0898U, 0x08U, 0x00U, 0U }, { 0x0894U, 0x07U, 0x01U, 0U }, { 0x0C94U, 0x00U, 0x00U, 0U },
    { 0x0CA0U, 0x00U, 0x00U, 0U }, { 0x0C90U, 0x0FU, 0x00U, 0U }, { 0x0C98U, 0x08U, 0x00U, 0U },
    { 0x0C94U, 0x07U, 0x01U, 0U }, { 0x0E30U, 0x00U, 0x00U, 0U }, { 0x0E28U, 0x04U, 0x00U, 0U },
    { 0x0E00U, 0x80U, 0x00U, 0U }, { 0x0E0CU, 0xFFU, 0x00U, 0U }, { 0x0E38U, 0x1FU, 0x00U, 0U },
    { 0x0E2CU, 0x01U, 0x00U, 0U }, { 0x0E34U, 0x0FU, 0x00U, 0U }, { 0x0E1CU, 0x0AU, 0x00U, 0U },
    { 0x0E14U, 0x60U, 0x00U, 0U }, { 0x0E3CU, 0xB8U, 0x00U, 0U }, { 0x0E04U, 0x0CU, 0x00U, 0U },
    { 0x0E20U, 0x00U, 0x00U, 0U }, { 0x0E08U, 0x10U, 0x00U, 1U }, { 0x0E10U, 0x52U, 0x00U, 0U },
    { 0x0030U, 0x00U, 0x00U, 0U }, { 0x0000U, 0x8EU, 0x00U, 0U }, { 0x0038U, 0xFEU, 0x00U, 0U },
    { 0x002CU, 0x01U, 0x00U, 0U }, { 0x0034U, 0x0FU, 0x00U, 0U }, { 0x001CU, 0x0AU, 0x00U, 0U },
    { 0x0014U, 0x60U, 0x00U, 0U }, { 0x003CU, 0xB8U, 0x00U, 0U }, { 0x0004U, 0x0CU, 0x00U, 0U },
    { 0x0020U, 0x00U, 0x00U, 0U }, { 0x0008U, 0x10U, 0x00U, 1U }, { 0x0010U, 0x52U, 0x00U, 0U },
    { 0x0430U, 0x00U, 0x00U, 0U }, { 0x0400U, 0x8EU, 0x00U, 0U }, { 0x0438U, 0xFEU, 0x00U, 0U },
    { 0x042CU, 0x01U, 0x00U, 0U }, { 0x0434U, 0x0FU, 0x00U, 0U }, { 0x041CU, 0x0AU, 0x00U, 0U },
    { 0x0414U, 0x60U, 0x00U, 0U }, { 0x043CU, 0xB8U, 0x00U, 0U }, { 0x0404U, 0x0CU, 0x00U, 0U },
    { 0x0420U, 0x00U, 0x00U, 0U }, { 0x0408U, 0x10U, 0x00U, 1U }, { 0x0410U, 0x52U, 0x00U, 0U },
    { 0x0830U, 0x00U, 0x00U, 0U }, { 0x0800U, 0x8EU, 0x00U, 0U }, { 0x0838U, 0xFEU, 0x00U, 0U },
    { 0x082CU, 0x01U, 0x00U, 0U }, { 0x0834U, 0x0FU, 0x00U, 0U }, { 0x081CU, 0x0AU, 0x00U, 0U },
    { 0x0814U, 0x60U, 0x00U, 0U }, { 0x083CU, 0xB8U, 0x00U, 0U }, { 0x0804U, 0x0CU, 0x00U, 0U },
    { 0x0820U, 0x00U, 0x00U, 0U }, { 0x0808U, 0x10U, 0x00U, 1U }, { 0x0810U, 0x52U, 0x00U, 0U },
    { 0x0C30U, 0x00U, 0x00U, 0U }, { 0x0C00U, 0x8EU, 0x00U, 0U }, { 0x0C38U, 0xFEU, 0x00U, 0U },
    { 0x0C2CU, 0x01U, 0x00U, 0U }, { 0x0C34U, 0x0FU, 0x00U, 0U }, { 0x0C1CU, 0x0AU, 0x00U, 0U },
    { 0x0C14U, 0x60U, 0x00U, 0U }, { 0x0C3CU, 0xB8U, 0x00U, 0U }, { 0x0C04U, 0x0CU, 0x00U, 0U },
    { 0x0C20U, 0x00U, 0x00U, 0U }, { 0x0C08U, 0x10U, 0x00U, 1U }, { 0x0C10U, 0x52U, 0x00U, 0U },
    { 0x0094U, 0xD7U, 0x00U, 0U }, { 0x005CU, 0x04U, 0x00U, 0U }, { 0x0060U, 0xBDU, 0x00U, 0U },
    { 0x0064U, 0x7FU, 0x00U, 0U }, { 0x0494U, 0xD7U, 0x00U, 0U }, { 0x045CU, 0x04U, 0x00U, 0U },
    { 0x0460U, 0xBDU, 0x00U, 0U }, { 0x0464U, 0x7FU, 0x00U, 0U }, { 0x0894U, 0xD7U, 0x00U, 0U },
    { 0x085CU, 0x04U, 0x00U, 0U }, { 0x0860U, 0xBDU, 0x00U, 0U }, { 0x0864U, 0x7FU, 0x00U, 0U },
    { 0x0C94U, 0xD7U, 0x00U, 0U }, { 0x0C5CU, 0x04U, 0x00U, 0U }, { 0x0C60U, 0xBDU, 0x00U, 0U },
    { 0x0C64U, 0x7FU, 0x00U, 0U },
};

const QcomCamCsiphyReg *qcom_cam_csiphy_sm8550_regs(uint32_t *out_count)
{
    if (out_count) *out_count = 100U;
    return kCsiphySm8550Regs;
}

uint8_t qcom_cam_csiphy_settle_cnt(uint64_t link_freq_hz, uint64_t timer_clk_hz)
{
    if (link_freq_hz == 0ULL || timer_clk_hz == 0ULL) return 0U;
    const uint64_t ui_ps = (1000000000000ULL / link_freq_hz) / 2ULL;
    const uint64_t t_hs_settle_ps = 85000ULL + 6ULL * ui_ps;
    const uint64_t timer_period_ps = 1000000000000ULL / timer_clk_hz;
    if (timer_period_ps == 0ULL) return 0U;
    const uint64_t raw = t_hs_settle_ps / timer_period_ps;
    return (raw > 6ULL) ? (uint8_t)(raw - 6ULL) : 0U;
}

uint8_t qcom_cam_csiphy_lane_mask(uint8_t lane_cnt, const uint8_t *lane_pos)
{
    uint8_t val = (1U << 7); /* CSIPHY_3PH_CMN_CSI_COMMON_CTRL5_CLK_ENABLE */
    if (!lane_pos || lane_cnt == 0U || lane_cnt > 4U) {
        return (uint8_t)(val | 0x55U); /* default 4 lanes at pos 0..3 -> 0xD5 */
    }
    for (uint8_t i = 0; i < lane_cnt; i++) {
        val |= (uint8_t)(1U << ((lane_pos[i] & 3U) * 2U));
    }
    return val;
}

void qcom_cam_csiphy_enable(const QcomCamOps *ops, uint32_t region,
                            uint8_t lane_cnt, const uint8_t *lane_pos,
                            uint64_t link_freq_hz, uint64_t timer_clk_hz)
{
    if (!ops) return;
    const uint8_t settle = qcom_cam_csiphy_settle_cnt(link_freq_hz, timer_clk_hz);
    const uint8_t lmask  = qcom_cam_csiphy_lane_mask(lane_cnt, lane_pos);

    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(5U), lmask);
    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(6U), 0x01U); /* COMMON_PWRDN_B */
    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(7U), 0x02U);
    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(0U), 0x00U);

    for (uint32_t i = 0; i < 100U; i++) {
        const uint32_t val = (kCsiphySm8550Regs[i].type == CSIPHY_PARAM_SETTLE_CNT_LOWER)
                                 ? (uint32_t)settle
                                 : (uint32_t)kCsiphySm8550Regs[i].val;
        ops->wr32(ops->ctx, region, kCsiphySm8550Regs[i].addr, val);
        if (kCsiphySm8550Regs[i].delay_us && ops->udelay) {
            ops->udelay(ops->ctx, kCsiphySm8550Regs[i].delay_us);
        }
    }
    for (uint32_t i = 11U; i < 22U; i++) {
        ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(i), 0U);
    }
}

void qcom_cam_csiphy_disable(const QcomCamOps *ops, uint32_t region)
{
    if (!ops) return;
    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(5U), 0U);
    ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(6U), 0U);
}

/* SM8550 CSIPHY v2.1.2. Offsets below are relative to the trio, NOT
 * CSIPHY_SM8550_CMN_OFF. Mode 2: 2015884800 pixels/s * 10 bits / 3 trios
 * falls in the 3.0 Gsym/s bin (6384 < 6719.616 <= 6840 Mbit/s per trio).
 * Reference: cam_csiphy_2_1_2_hwreg.h, datarate_212_3p0Gsps and
 * csiphy_3ph_v2_1_2_reg. No skew/sweep requested by the mode. */
typedef struct { uint16_t off; uint8_t val; } TrioReg;
static const TrioReg kTrioRate[] QCOM_CAM_RO_DATA = {
    {0x68, 0xf1}, {0x94, 0x01}, {0x88, 0x20}, {0x78, 0x17},
    {0x6c, 0x3d}, {0x8c, 0x30}, {0x70, 0x01}, {0x74, 0x00},
};
static const TrioReg kTrioConfig[] QCOM_CAM_RO_DATA = {
    {0x04, 0x00}, {0xe4, 0x00}, {0xe8, 0x7f}, {0xec, 0x7f},
    {0x18, 0x3e}, {0x1c, 0x41}, {0x20, 0x41}, {0x24, 0x7f},
    {0x28, 0x00}, {0x2c, 0x00}, {0x64, 0x01}, {0x44, 0xb2},
    {0x110, 0x35}, {0xbc, 0xd0}, {0x54, 0x00}, {0x40, 0x00},
    {0x60, 0xa8}, {0x84, 0x00}, {0x90, 0x02},
};

static void program_trios(const QcomCamOps *ops, uint32_t region, uint8_t settle)
{
    for (uint32_t base = 0x200U; base <= 0xa00U; base += 0x400U) {
        for (uint32_t i = 0; i < sizeof(kTrioRate) / sizeof(kTrioRate[0]); ++i)
            ops->wr32(ops->ctx, region, base + kTrioRate[i].off, kTrioRate[i].val);
    }
    ops->udelay(ops->ctx, 10U);
    for (uint32_t base = 0x200U; base <= 0xa00U; base += 0x400U) {
        ops->wr32(ops->ctx, region, base + 0x0cU, settle);
        ops->wr32(ops->ctx, region, base + 0x08U, 0U);
        ops->wr32(ops->ctx, region, base + 0x10U, 0U);
        ops->wr32(ops->ctx, region, base + 0x14U, 0U);
    }
    for (uint32_t base = 0x200U; base <= 0xa00U; base += 0x400U) {
        ops->wr32(ops->ctx, region, base + 0xf4U, 0U);
        ops->wr32(ops->ctx, region, base + 0xf8U, 0U);
        ops->wr32(ops->ctx, region, base + 0xfcU, 0U);
        ops->wr32(ops->ctx, region, base + 0xf0U, 0xefU);
        ops->udelay(ops->ctx, 3U);
    }
    for (uint32_t base = 0x200U; base <= 0xa00U; base += 0x400U) {
        for (uint32_t i = 0; i < sizeof(kTrioConfig) / sizeof(kTrioConfig[0]); ++i)
            ops->wr32(ops->ctx, region, base + kTrioConfig[i].off, kTrioConfig[i].val);
    }
}

static void program_dphy_212(const QcomCamOps *ops, uint32_t region, uint8_t settle)
{
    /* v2.1.2 initializes the clock and lane 0 before calibration. The last
     * 16 mainline entries are optional skew calibration, absent in mode 2. */
    ops->wr32(ops->ctx, region, 0xe94U, 0U);
    ops->wr32(ops->ctx, region, 0xea0U, 0U);
    for (uint32_t i = 0; i < 84U; ++i) {
        if (i == 3U) ops->wr32(ops->ctx, region, 0x094U, 0U);
        const QcomCamCsiphyReg *r = &kCsiphySm8550Regs[i];
        ops->wr32(ops->ctx, region, r->addr,
                  r->type == CSIPHY_PARAM_SETTLE_CNT_LOWER ? settle : r->val);
        if (r->delay_us) ops->udelay(ops->ctx, r->delay_us);
    }
}

int qcom_cam_csiphy_enable_nuwa(const QcomCamOps *ops, uint32_t region,
                                uint8_t lanes, const uint8_t *positions,
                                uint8_t cphy, uint64_t rate_hz, uint8_t settle)
{
    if (!ops || !ops->wr32 || !ops->udelay || !positions || !settle || cphy > 1U) return -1;
    if (cphy) {
        if (region != QCOM_CAM_REG_CSIPHY2 || lanes != 3U ||
            rate_hz <= 2800000000ULL || rate_hz > 3000000000ULL) return -1;
    } else if (lanes != 4U || (region != QCOM_CAM_REG_CSIPHY3 &&
               region != QCOM_CAM_REG_CSIPHY4 && region != QCOM_CAM_REG_CSIPHY5)) return -1;
    for (uint32_t i = 0; i < lanes; ++i) if (positions[i] != i) return -1;

    ops->wr32(ops->ctx, region, 0x1000U, 1U);
    ops->udelay(ops->ctx, 1U);
    /* D-PHY clock is bit 7. C-PHY has embedded clocks, bits 1/3/5 only. */
    ops->wr32(ops->ctx, region, 0x1014U, cphy ? 0x2aU : 0xd5U);
    ops->wr32(ops->ctx, region, 0x1084U, 0U);
    ops->wr32(ops->ctx, region, 0x108cU, 0U);
    ops->udelay(ops->ctx, 1U);
    ops->wr32(ops->ctx, region, 0x101cU, 0x7aU);
    ops->wr32(ops->ctx, region, 0x1018U, 1U);
    if (cphy) program_trios(ops, region, settle);
    else program_dphy_212(ops, region, settle);
    /* Only CSID has an interrupt handler here. Keep local PHY IRQs masked. */
    for (uint32_t i = 11U; i < 22U; ++i)
        ops->wr32(ops->ctx, region, CSIPHY_SM8550_CMN_CTRL(i), 0U);
    ops->udelay(ops->ctx, 100U);
    ops->wr32(ops->ctx, region, 0x1000U, cphy ? 0x0eU : 0x02U);
    if (cphy) ops->udelay(ops->ctx, 0xbe8U);
    return 0;
}
