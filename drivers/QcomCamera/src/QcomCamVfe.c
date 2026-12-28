/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamVfe.c - SM8550 Titan 780 VFE_LITE (Gen3) write-master DMA & APPS SMMU bypass.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-vfe-gen3.c.
 */
#include "QcomCamVfe.h"

int qcom_cam_vfe_wm_start(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm,
                          uint64_t initial_pa, uint32_t stride, uint32_t height)
{
    if (!ops || stride == 0U || height == 0U) return -1;
    const uint32_t aligned_stride = (stride + 15U) & ~15U;
    const uint64_t frame_bytes    = (uint64_t)aligned_stride * (uint64_t)height;
    if (initial_pa == 0ULL || (initial_pa & 0xFFULL) != 0ULL ||
        initial_pa + frame_bytes > VFE780_MAX_PA) {
        return -2;
    }

    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CGC_OVERRIDE, VFE780_WM_CGC_OVERRIDE_ALL);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_TEST_BUS_CTRL, 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_ADDR(wm), (uint32_t)(initial_pa >> 8));
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAME_INCR(wm), (uint32_t)(frame_bytes >> 8));
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_CFG_0(wm), VFE780_WM_IMAGE_CFG_DEFAULT);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_CFG_2(wm), VFE780_WM_IMAGE_CFG_DEFAULT);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_PACKER_CFG(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAMEDROP_PER(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_FRAMEDROP_PAT(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IRQ_SUB_PER(wm), 0U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IRQ_SUB_PAT(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_MMU_PREF_CFG(wm), 1U);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_MMU_PREF_MAX(wm), 0xFFFFFFFFU);
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CFG(wm), VFE780_WM_CFG_EN | VFE780_WM_CFG_MODE);
    return 0;
}

int qcom_cam_vfe_wm_update(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm, uint64_t pa)
{
    if (!ops || pa == 0ULL || (pa & 0xFFULL) != 0ULL || pa >= VFE780_MAX_PA) return -1;
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_IMAGE_ADDR(wm), (uint32_t)(pa >> 8));
    return 0;
}

void qcom_cam_vfe_wm_stop(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm)
{
    if (!ops) return;
    ops->wr32(ops->ctx, vfe_region, VFE780_BUS_WM_CFG(wm), 0U);
}

static uint32_t smmu_addr_bits(uint32_t code)
{
    switch (code) {
    case 0U: return 32U;
    case 1U: return 36U;
    case 2U: return 40U;
    case 3U: return 42U;
    case 4U: return 44U;
    case 5U: return 48U;
    default: return 0U;
    }
}

int qcom_cam_smmu_ensure_bypass_range(const QcomCamOps *ops, uint64_t dma_pa,
                                      uint64_t dma_bytes, uint32_t *out_cb)
{
    if (!ops) return -1;
    int locked = 0;
    if (ops->smmu_lock) {
        if (!ops->smmu_lock(ops->ctx)) return -2;
        locked = 1;
    }

    int rc = -3;
    const uint32_t scr0  = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x000U);
    /* ARM SMMUv2 SCR0.CLIENTPD (bit 0): 1 = global bypass, 0 = translation enabled. */
    if ((scr0 & 1U) != 0U) {
        if (out_cb) *out_cb = QCOM_CAM_SMMU_GLOBAL_BYPASS;
        rc = 0;
        goto out;
    }

    const uint32_t sidr0 = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x020U);
    const uint32_t sidr1 = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x024U);
    const uint32_t sidr2 = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x028U);
    if ((sidr0 & (1U << 30)) == 0U || (sidr2 & (1U << 12)) == 0U) goto out;

    if (dma_bytes != 0ULL) {
        for (uint32_t shift = 0U; shift <= 8U; shift += 4U) {
            const uint32_t bits = smmu_addr_bits((sidr2 >> shift) & 0xFU);
            if (bits == 0U) goto out;
            if (bits < 64U) {
                const uint64_t limit = 1ULL << bits;
                if (dma_pa >= limit || dma_bytes > limit - dma_pa) goto out;
            }
        }
    }

    const uint32_t num_page = 1U << (((sidr1 >> 28) & 7U) + 1U);
    const uint32_t num_cb   = sidr1 & 0xFFU;
    uint32_t num_smr        = sidr0 & 0xFFU;
    if ((sidr1 >> 31) != 0U || num_smr == 0U || num_page > 128U ||
        num_cb < 2U || num_cb > 128U || (num_page + num_cb) * 0x1000U > 0x000D0000U) {
        goto out;
    }
    if (num_smr > 128U) num_smr = 128U;

    const uint32_t pg_size = 0x1000U;
    const uint32_t cb_base = num_page * pg_size;
    /* SM8550: 66 belongs to USB, 67/68 to TZ/HYP. Never probe their CB
     * pages, even when a matching SMR points there. Leave the board's
     * shared high bypass bank alone rather than assuming NUMCB - 1 is free. */
    const uint32_t cb_limit = num_cb < 66U ? num_cb : 66U;
    uint8_t cb_used[66] = { 0 };

    const uint32_t sids[2] = {
        SM8550_CAM_SMMU_SID,
        SM8550_CAM_SMMU_SID | SM8550_CAM_SMMU_MASK,
    };
    const uint32_t sid_count = (sids[0] == sids[1]) ? 1U : 2U;

    uint32_t slots[2]  = { 0xFFFFFFFFU, 0xFFFFFFFFU };
    int      reused[2] = { 0, 0 };

    /* Scan top-down to match board SMR allocation (keeps low firmware/peripheral slots untouched). */
    for (uint32_t n = num_smr; n > 0U; n--) {
        const uint32_t i    = n - 1U;
        const uint32_t smr  = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0800U + 4U * i);
        const uint32_t s2cr = ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * i);
        if ((smr & 0x80000000U) == 0U) {
            if (smr == 0U && (s2cr == 0x00020000U || s2cr == 0U)) {
                for (uint32_t k = 0U; k < sid_count; k++) {
                    if (!reused[k] && slots[k] == 0xFFFFFFFFU &&
                        (k == 0U || i != slots[0])) {
                        slots[k] = i;
                        break;
                    }
                }
            }
            continue;
        }

        const uint32_t id       = smr & 0x7FFFU;
        const uint32_t mask     = (smr >> 16) & 0x7FFFU;
        const uint32_t s2type   = (s2cr >> 16) & 3U;
        const uint32_t cb       = s2cr & 0xFFU;
        if (s2type == 0U && cb < cb_limit) cb_used[cb] = 1U;

        for (uint32_t k = 0U; k < sid_count; k++) {
            if (((sids[k] ^ id) & 0x7FFFU & ~mask) != 0U) continue;
            /* Existing routes to the known shared bank 69 remain valid. */
            const uint32_t sctlr = (s2type == 0U && cb < num_cb && (cb < cb_limit || cb == 69U))
                                       ? ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_base + cb * pg_size)
                                       : 0xFFFFFFFFU;
            if (s2type == 1U || (s2type == 0U && (sctlr & 1U) == 0U)) {
                if (reused[k]) { rc = -4; goto out; } /* duplicate matching entry */
                reused[k] = 1;
                slots[k]  = i;
            } else {
                rc = -4; /* conflicting translating mapping for camera SID */
                goto out;
            }
        }
    }

    uint32_t need_write = 0U;
    for (uint32_t k = 0U; k < sid_count; k++) {
        if (!reused[k]) {
            need_write = 1U;
            if (slots[k] == 0xFFFFFFFFU) { rc = -5; goto out; }
        }
    }

    /* Reuse unmapped-only-free check: if both SIDs already exist as bypass, leave hardware untouched. */
    if (!need_write) {
        if (out_cb) *out_cb = QCOM_CAM_SMMU_ALREADY_MAPPED;
        rc = 0;
        goto out;
    }

    /* Allocate bottom-up under the shared SMMU lock. A disabled stage-1
     * bit alone does not make a context free: skip live routes, programmed
     * bank attributes, nonzero control and pending faults (CB_FSR). */
    uint32_t cb_idx = 0U;
    for (; cb_idx < cb_limit; ++cb_idx) {
        const uint32_t off = cb_base + cb_idx * pg_size;
        if (cb_used[cb_idx] ||
            ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 4U * cb_idx) ||
            ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x800U + 4U * cb_idx) ||
            ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, off) ||
            ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, off + 0x58U)) continue;
        break;
    }
    if (cb_idx == cb_limit) { rc = -6; goto out; }
    const uint32_t cb_off = cb_base + cb_idx * pg_size;
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off, 0U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x800U + 4U * cb_idx, 1U);
    ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 4U * cb_idx, 0x00010000U);
    if (ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, cb_off) != 0U ||
        ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 0x800U + 4U * cb_idx) != 1U ||
        ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, pg_size + 4U * cb_idx) != 0x00010000U) {
        rc = -7;
        goto out;
    }

    /* Program unmasked exact-SID entries (S2CR before SMR, no TLBSYNC). */
    for (uint32_t k = 0U; k < sid_count; k++) {
        if (reused[k]) continue;
        const uint32_t slot    = slots[k];
        const uint32_t smr_val = 0x80000000U | (sids[k] & 0x7FFFU);
        ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * slot, cb_idx);
        if (ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * slot) != cb_idx) {
            rc = -8;
            goto out;
        }
        ops->wr32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0800U + 4U * slot, smr_val);
        if (ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0800U + 4U * slot) != smr_val ||
            ops->rd32(ops->ctx, QCOM_CAM_REG_APPS_SMMU, 0x0C00U + 4U * slot) != cb_idx) {
            rc = -9;
            goto out;
        }
    }

    if (out_cb) *out_cb = cb_idx;
    rc = 0;

out:
    if (locked && ops->smmu_unlock) ops->smmu_unlock(ops->ctx);
    return rc;
}

int qcom_cam_smmu_ensure_bypass(const QcomCamOps *ops, uint32_t *out_cb)
{
    return qcom_cam_smmu_ensure_bypass_range(ops, 0ULL, 0ULL, out_cb);
}
