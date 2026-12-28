/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamCsiphy.h"

typedef struct {
    uint32_t addr[256];
    uint32_t val[256];
    uint32_t count;
    uint32_t delays;
} FakePhy;

static uint32_t phy_rd(void *ctx, uint32_t region, uint32_t off) { (void)ctx; (void)region; (void)off; return 0U; }
static void phy_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    (void)region;
    FakePhy *p = (FakePhy *)ctx;
    assert(p->count < 256U);
    p->addr[p->count] = off;
    p->val[p->count]  = val;
    p->count++;
}
static void phy_ud(void *ctx, uint32_t us) { ((FakePhy *)ctx)->delays += us; }

int main(void)
{
    /* 1. Verify exact Linux settle_cnt formula */
    assert(qcom_cam_csiphy_settle_cnt(850000000ULL, 400000000ULL) == CSIPHY_SM8550_DEFAULT_SETTLE);
    assert(qcom_cam_csiphy_settle_cnt(0ULL, 400000000ULL) == 0U);
    assert(qcom_cam_csiphy_settle_cnt(850000000ULL, 0ULL) == 0U);

    /* 2. Verify lane mask calculation for 4-lane and 1-lane */
    const uint8_t four_lanes[4] = { 0, 1, 2, 3 };
    const uint8_t one_lane[1]   = { 0 };
    assert(qcom_cam_csiphy_lane_mask(4U, four_lanes) == 0xD5U);
    assert(qcom_cam_csiphy_lane_mask(1U, one_lane) == 0x81U);

    /* 3. Verify 100-entry SM8550 table programmed with dynamic settle_cnt */
    uint32_t nregs = 0U;
    const QcomCamCsiphyReg *tbl = qcom_cam_csiphy_sm8550_regs(&nregs);
    assert(tbl && nregs == 100U);

    FakePhy fp;
    memset(&fp, 0, sizeof(fp));
    const QcomCamOps ops = { &fp, phy_rd, phy_wr, phy_ud, NULL, NULL, NULL, NULL, NULL };
    qcom_cam_csiphy_enable(&ops, QCOM_CAM_REG_CSIPHY3, 4U, four_lanes, 850000000ULL, 400000000ULL);
    /* 4 CMN setup + 100 lane regs + 11 IRQ mask clears = 115 writes */
    assert(fp.count == 115U);
    assert(fp.addr[0] == CSIPHY_SM8550_CMN_CTRL(5U) && fp.val[0] == 0xD5U);
    assert(fp.addr[1] == CSIPHY_SM8550_CMN_CTRL(6U) && fp.val[1] == 0x01U);
    assert(fp.delays == 5U); /* 5 lane settle delays of 1 us each */
    /* Verify settle_cnt overrides happened at type==1 entries */
    uint32_t settle_hits = 0U;
    for (uint32_t i = 0; i < 100U; i++) {
        if (tbl[i].type == CSIPHY_PARAM_SETTLE_CNT_LOWER) {
            assert(fp.val[4U + i] == 0x1DU);
            settle_hits++;
        }
    }
    assert(settle_hits == 5U);

    qcom_cam_csiphy_disable(&ops, QCOM_CAM_REG_CSIPHY3);
    assert(fp.val[fp.count - 2U] == 0U && fp.val[fp.count - 1U] == 0U);

    /* Verify v2.1.2 relative offsets, rate, ordering and rejection before writes. */
    memset(&fp, 0, sizeof(fp));
    const uint8_t bad_trio[3] = { 0, 1, 1 };
    assert(qcom_cam_csiphy_enable_nuwa(&ops, QCOM_CAM_REG_CSIPHY2, 3, bad_trio, 1, 2947200000ULL, 30) < 0);
    assert(qcom_cam_csiphy_enable_nuwa(&ops, QCOM_CAM_REG_CSIPHY2, 3, four_lanes, 1, 2500000000ULL, 30) < 0);
    assert(fp.count == 0U);
    assert(!qcom_cam_csiphy_enable_nuwa(&ops, QCOM_CAM_REG_CSIPHY2, 3, four_lanes, 1, 2947200000ULL, 30));
    assert(fp.count == 123U && fp.delays == 3169U);
    assert(fp.addr[0] == 0x1000U && fp.val[0] == 1U);
    assert(fp.addr[1] == 0x1014U && fp.val[1] == 0x2aU);
    for (uint32_t i = 0; i < 3U; ++i) {
        assert(fp.addr[6U + 8U*i] == 0x268U + 0x400U*i && fp.val[6U + 8U*i] == 0xf1U);
        assert(fp.addr[30U + 4U*i] == 0x20cU + 0x400U*i && fp.val[30U + 4U*i] == 30U);
        assert(fp.addr[54U + 19U*i] == 0x204U + 0x400U*i);
    }
    for (uint32_t i = 0; i < fp.count; ++i) assert(fp.addr[i] <= 0x108cU);
    assert(fp.addr[122] == 0x1000U && fp.val[122] == 0xeU);
    memset(&fp, 0, sizeof(fp));
    assert(!qcom_cam_csiphy_enable_nuwa(&ops, QCOM_CAM_REG_CSIPHY4, 4, four_lanes, 0, 843200000ULL, 28));
    assert(fp.count == 105U && fp.val[1] == 0xd5U && fp.val[104] == 2U);
    settle_hits = 0;
    for (uint32_t i = 0; i < fp.count; ++i) {
        if ((fp.addr[i] & 0x1ffU) == 8U) {
            assert(fp.val[i] == 28U);
            ++settle_hits;
        }
    }
    assert(settle_hits == 5U);

    printf("PASS cam_csiphy_host\n");
    return 0;
}
