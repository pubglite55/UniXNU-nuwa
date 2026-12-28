/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "QcomCamCsid.h"
#include "QcomCamVfe.h"

typedef struct {
    uint32_t csid_top_st, csid_rx_st, csid_bd_st, csid_rdi_st;
    uint32_t csid_rx_cfg0, csid_rdi_cfg0, csid_rdi_ctrl, csid_rup_aup;
    uint32_t vfe_addr, vfe_incr, vfe_cfg;
    uint32_t smmu_scr0, smmu_idr0, smmu_idr1, smmu_idr2;
    uint32_t smmu_smr[128], smmu_s2cr[128];
    uint32_t smmu_cbar[128], smmu_cba2r[128], smmu_cb_sctlr[128];
    uint32_t smmu_smr_writes, smmu_s2cr_writes, smmu_cb_writes, smmu_tlbsync;
    uint32_t smmu_fail_smr_rb;
    int      lock_calls, unlock_calls;
} FakeCv;

static uint32_t cv_rd(void *ctx, uint32_t region, uint32_t off)
{
    FakeCv *f = (FakeCv *)ctx;
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        /* No reads OR writes through reserved context windows. */
        assert(off < 0x1000U + 4U * 66U || off >= 0x1000U + 4U * 69U);
        assert(off < 0x1800U + 4U * 66U || off >= 0x1800U + 4U * 69U);
        assert(off < 0x80000U + 0x1000U * 66U || off >= 0x80000U + 0x1000U * 69U);
    }
    if (region == QCOM_CAM_REG_CSID_LITE0) {
        if (off == CSID780_HW_VERSION) return 0x07080000U;
        if (off == CSID780_TOP_IRQ_STATUS) return f->csid_top_st;
        if (off == CSID780_RX_IRQ_STATUS) return f->csid_rx_st;
        if (off == CSID780_BUF_DONE_IRQ_STATUS) return f->csid_bd_st;
        if (off == CSID780_RDI_IRQ_STATUS(0U)) return f->csid_rdi_st;
        return 0U;
    }
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off == 0x000U) return f->smmu_scr0;
        if (off == 0x020U) return f->smmu_idr0;
        if (off == 0x024U) return f->smmu_idr1;
        if (off == 0x028U) return f->smmu_idr2;
        if (off >= 0x0800U && off < 0x0A00U) {
            uint32_t idx = (off - 0x0800U) / 4U;
            return f->smmu_fail_smr_rb ? 0U : f->smmu_smr[idx];
        }
        if (off >= 0x0C00U && off < 0x0E00U) return f->smmu_s2cr[(off - 0x0C00U) / 4U];
        if (off >= 0x1000U && off < 0x1200U) return f->smmu_cbar[(off - 0x1000U) / 4U];
        if (off >= 0x1800U && off < 0x1A00U) return f->smmu_cba2r[(off - 0x1800U) / 4U];
        const uint32_t num_page = 1U << (((f->smmu_idr1 >> 28) & 7U) + 1U);
        const uint32_t cb_base  = num_page * 0x1000U;
        if (off >= cb_base && off < cb_base + 128U * 0x1000U && ((off - cb_base) & 0xFFFU) == 0U) {
            return f->smmu_cb_sctlr[(off - cb_base) / 0x1000U];
        }
    }
    return 0U;
}

static void cv_wr(void *ctx, uint32_t region, uint32_t off, uint32_t val)
{
    FakeCv *f = (FakeCv *)ctx;
    if (region == QCOM_CAM_REG_APPS_SMMU) {
        /* No reads OR writes through reserved context windows. */
        assert(off < 0x1000U + 4U * 66U || off >= 0x1000U + 4U * 69U);
        assert(off < 0x1800U + 4U * 66U || off >= 0x1800U + 4U * 69U);
        assert(off < 0x80000U + 0x1000U * 66U || off >= 0x80000U + 0x1000U * 69U);
    }
    if (region == QCOM_CAM_REG_CSID_LITE0) {
        if (off == CSID780_RST_CMD) f->csid_top_st = CSID780_TOP_IRQ_RESET_DONE;
        if (off == CSID780_TOP_IRQ_CLEAR) f->csid_top_st &= ~val;
        if (off == CSID780_RX_IRQ_CLEAR) f->csid_rx_st &= ~val;
        if (off == CSID780_BUF_DONE_IRQ_CLEAR) f->csid_bd_st &= ~val;
        if (off == CSID780_RDI_IRQ_CLEAR(0U)) f->csid_rdi_st &= ~val;
        if (off == CSID780_RX_CFG0) f->csid_rx_cfg0 = val;
        if (off == CSID780_RDI_CFG0(0U)) f->csid_rdi_cfg0 = val;
        if (off == CSID780_RDI_CTRL(0U)) f->csid_rdi_ctrl = val;
        if (off == CSID780_RUP_AUP_CMD) f->csid_rup_aup = val;
    } else if (region == QCOM_CAM_REG_VFE_LITE0) {
        if (off == VFE780_BUS_WM_IMAGE_ADDR(0U)) f->vfe_addr = val;
        if (off == VFE780_BUS_WM_FRAME_INCR(0U)) f->vfe_incr = val;
        if (off == VFE780_BUS_WM_CFG(0U)) f->vfe_cfg = val;
    } else if (region == QCOM_CAM_REG_APPS_SMMU) {
        if (off >= 0x0800U && off < 0x0A00U) {
            f->smmu_smr[(off - 0x0800U) / 4U] = val;
            f->smmu_smr_writes++;
        } else if (off >= 0x0C00U && off < 0x0E00U) {
            f->smmu_s2cr[(off - 0x0C00U) / 4U] = val;
            f->smmu_s2cr_writes++;
        } else if (off >= 0x1000U && off < 0x1200U) {
            f->smmu_cbar[(off - 0x1000U) / 4U] = val;
            f->smmu_cb_writes++;
        } else if (off >= 0x1800U && off < 0x1A00U) {
            f->smmu_cba2r[(off - 0x1800U) / 4U] = val;
            f->smmu_cb_writes++;
        } else if (off == 0x070U) {
            f->smmu_tlbsync++;
        } else {
            const uint32_t num_page = 1U << (((f->smmu_idr1 >> 28) & 7U) + 1U);
            const uint32_t cb_base  = num_page * 0x1000U;
            if (off >= cb_base && off < cb_base + 128U * 0x1000U && ((off - cb_base) & 0xFFFU) == 0U) {
                f->smmu_cb_sctlr[(off - cb_base) / 0x1000U] = val;
                f->smmu_cb_writes++;
            }
        }
    }
}

static void reset_smmu_sm8550(FakeCv *f)
{
    memset(f->smmu_smr, 0, sizeof(f->smmu_smr));
    for (uint32_t i = 0; i < 128U; i++) f->smmu_s2cr[i] = 0x00020000U;
    memset(f->smmu_cbar, 0, sizeof(f->smmu_cbar));
    memset(f->smmu_cba2r, 0, sizeof(f->smmu_cba2r));
    memset(f->smmu_cb_sctlr, 0, sizeof(f->smmu_cb_sctlr));
    f->smmu_scr0 = 0x002F0406U; /* CLIENTPD=0 -> translation enabled */
    f->smmu_idr0 = 0x4C017E69U; /* AArch64 S1, num_smr=105 */
    f->smmu_idr1 = 0x60000046U; /* 4K pages, num_page=128, num_cb=70 */
    f->smmu_idr2 = 0x00005111U; /* IAS=OAS=UBS=36-bit, VA64=1 */
    f->smmu_smr_writes = f->smmu_s2cr_writes = f->smmu_cb_writes = f->smmu_tlbsync = 0U;
    f->smmu_fail_smr_rb = 0U;
    /* Populate pre-existing slots just like live board (0..8 + 103..104) */
    f->smmu_smr[103] = 0x80001401U; f->smmu_s2cr[103] = 69U;
    f->smmu_smr[104] = 0x80000060U; f->smmu_s2cr[104] = 69U;
    f->smmu_cb_sctlr[69] = 0U;
    f->smmu_cbar[69]     = 0x00010000U;
    f->smmu_cba2r[69]    = 1U;
}

static int fake_lock(void *ctx) { ((FakeCv *)ctx)->lock_calls++; return 1; }
static void fake_unlock(void *ctx) { ((FakeCv *)ctx)->unlock_calls++; }

int main(void)
{
    FakeCv f;
    memset(&f, 0, sizeof(f));
    const QcomCamOps ops = { &f, cv_rd, cv_wr, NULL, NULL, NULL, NULL, fake_lock, fake_unlock };

    /* 1. CSID_LITE0 reset, stream config, RUP/AUP, ISR */
    uint32_t ver = 0U;
    assert(qcom_cam_csid_reset(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, NULL, &ver) == 0);
    assert(ver == 0x07080000U);

    const QcomCamCsidConfig trio = { 2U, 3U, 0x0210U, 0U, 0U, CSID780_DT_RAW10, 1U };
    qcom_cam_csid_configure_stream(&ops, QCOM_CAM_REG_CSID_LITE0, &trio, 1);
    assert(f.csid_rx_cfg0 == (2U | (0x0210U << 4) | (3U << 20) | (1U << 24)));
    const QcomCamCsidConfig ccfg = { 3U, 4U, 0x3210U, 0U, 0U, CSID780_DT_RAW10, 0U };
    qcom_cam_csid_configure_stream(&ops, QCOM_CAM_REG_CSID_LITE0, &ccfg, 1);
    assert(f.csid_rx_cfg0 == (3U | (0x3210U << 4) | (4U << 20)));
    assert((f.csid_rdi_cfg0 & CSID780_RDI_CFG0_EN) != 0U);
    assert(((f.csid_rdi_cfg0 >> 16) & 0x3FU) == CSID780_DT_RAW10);
    assert(f.csid_rdi_ctrl == CSID780_RDI_CTRL_START);

    qcom_cam_csid_rup_aup(&ops, QCOM_CAM_REG_CSID_LITE0, 0U);
    assert(f.csid_rup_aup == ((1U << 4) | (1U << 20)));

    QcomCamCsidIrqEvent ev;
    assert(qcom_cam_csid_handle_irq(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, &ev) == 0);
    f.csid_bd_st  = CSID780_LITE_BUF_DONE_RDI(0U);
    f.csid_rdi_st = CSID780_RDI_IRQ_RUP_DONE;
    assert(qcom_cam_csid_handle_irq(&ops, QCOM_CAM_REG_CSID_LITE0, 0U, &ev) == 1);
    assert(ev.buf_done == 1 && ev.rup_done == 1 && ev.reset_done == 0);

    /* 2. VFE_LITE0 WM0 with 40-bit PA > 4 GiB */
    const uint64_t pa40 = 0x0000000240000100ULL;
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, pa40, 5104U, 2296U) == 0);
    assert(f.vfe_addr == (uint32_t)(pa40 >> 8));
    assert(f.vfe_incr == ((5104U * 2296U) >> 8));
    assert(f.vfe_cfg == (VFE780_WM_CFG_EN | VFE780_WM_CFG_MODE));
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, 0x101ULL, 5104U, 2296U) < 0); /* unaligned */
    assert(qcom_cam_vfe_wm_start(&ops, QCOM_CAM_REG_VFE_LITE0, 0U, 0x0000020000000000ULL, 5104U, 2296U) < 0); /* >40-bit */

    /* 3. APPS SMMU SM8550-exact bypass scenarios */
    uint32_t cb = 0U;
    /* Global bypass: ARM SMMUv2 SCR0.CLIENTPD (bit 0) = 1 */
    reset_smmu_sm8550(&f);
    f.smmu_scr0 = 1U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == QCOM_CAM_SMMU_GLOBAL_BYPASS);
    assert(f.smmu_smr_writes == 0U && f.smmu_cb_writes == 0U);

    /* Address width check: 36-bit IDR2 rejects >= 64 GiB */
    reset_smmu_sm8550(&f);
    assert(qcom_cam_smmu_ensure_bypass_range(&ops, 0x1000000000ULL, 0x1000U, &cb) == -3);

    /* Conflicting translating mapping -> fail closed (-4) */
    reset_smmu_sm8550(&f);
    f.smmu_smr[0] = 0x80000000U | (0x0020U << 16) | 0x0800U;
    f.smmu_s2cr[0] = 0U; /* type 0 translating */
    f.smmu_cb_sctlr[0] = 1U; /* MMU enabled */
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == -4);

    /* Already bypassed (masked entry covering both 0x800 and 0x820) -> no writes */
    f.smmu_cb_sctlr[0] = 0U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == QCOM_CAM_SMMU_ALREADY_MAPPED);
    assert(f.smmu_smr_writes == 0U && f.smmu_cb_writes == 0U);

    /* Live SM8550 state: CLIENTPD=0, cb 69 bank_ready -> skip CB rewrites, NO TLBSYNC,
     * allocate top-down (slots 102 & 101, avoiding slot 9), unmasked 0x80000800 & 0x80000820. */
    reset_smmu_sm8550(&f);
    f.smmu_smr[0] = 0x80000444U;
    f.smmu_s2cr[0] = 0U; /* CB0 already referenced even with SCTLR.M clear */
    f.smmu_cbar[1] = 1U;
    f.smmu_cba2r[2] = 1U;
    f.smmu_cb_sctlr[3] = 1U;
    assert(qcom_cam_smmu_ensure_bypass_range(&ops, 0x8A3400000ULL, 0xB30000ULL, &cb) == 0 && cb == 4U);
    assert(f.smmu_cb_writes == 3U);
    assert(f.smmu_cbar[4] == 0x10000U && f.smmu_cba2r[4] == 1U);
    assert(f.smmu_s2cr[103] == 69U && f.smmu_s2cr[104] == 69U);
    assert(f.smmu_tlbsync == 0U);
    assert(f.smmu_s2cr_writes == 2U && f.smmu_smr_writes == 2U);
    assert(f.smmu_s2cr[102] == 4U && f.smmu_smr[102] == 0x80000800U);
    assert(f.smmu_s2cr[101] == 4U && f.smmu_smr[101] == 0x80000820U);
    assert(f.smmu_smr[9] == 0U);
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == 0 && cb == QCOM_CAM_SMMU_ALREADY_MAPPED);
    assert(f.smmu_cb_writes == 3U && f.smmu_smr_writes == 2U);

    reset_smmu_sm8550(&f);
    for (uint32_t i = 0; i < 66U; ++i) f.smmu_cb_sctlr[i] = 1U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == -6);
    assert(!f.smmu_cb_writes && !f.smmu_smr_writes);
    for (uint32_t i = 66U; i <= 68U; ++i) {
        reset_smmu_sm8550(&f);
        f.smmu_smr[0] = 0x80000800U;
        f.smmu_s2cr[0] = i;
        assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == -4);
        assert(!f.smmu_cb_writes && !f.smmu_smr_writes);
    }

    /* SMR readback failure returns -9 and still unlocks */
    reset_smmu_sm8550(&f);
    f.smmu_fail_smr_rb = 1U;
    assert(qcom_cam_smmu_ensure_bypass(&ops, &cb) == -9);

    assert(f.lock_calls == 11 && f.unlock_calls == 11);

    printf("PASS cam_csid_vfe_host\n");
    return 0;
}
