/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamVfe.h - Qualcomm SM8550 Titan 780 VFE_LITE (Gen3) write-master DMA engine.
 *
 * Aligns 1:1 with Linux drivers/media/platform/qcom/camss/camss-vfe-gen3.c.
 */
#ifndef QCOM_CAM_VFE_H
#define QCOM_CAM_VFE_H

#include "QcomCamHw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define VFE780_LITE_BUS_BASE          0x0200U
#define VFE780_BUS_WM_CGC_OVERRIDE    (VFE780_LITE_BUS_BASE + 0x008U)
#define VFE780_WM_CGC_OVERRIDE_ALL    0x07FFFFFFU
#define VFE780_BUS_WM_TEST_BUS_CTRL   (VFE780_LITE_BUS_BASE + 0x0DCU)

#define VFE780_BUS_WM_CFG(n)          (VFE780_LITE_BUS_BASE + 0x200U + 0x100U * (n))
#define VFE780_WM_CFG_EN              (1U << 0)
#define VFE780_WM_CFG_MODE            (1U << 16)
#define VFE780_BUS_WM_IMAGE_ADDR(n)   (VFE780_LITE_BUS_BASE + 0x204U + 0x100U * (n))
#define VFE780_BUS_WM_FRAME_INCR(n)   (VFE780_LITE_BUS_BASE + 0x208U + 0x100U * (n))
#define VFE780_BUS_WM_IMAGE_CFG_0(n)  (VFE780_LITE_BUS_BASE + 0x20CU + 0x100U * (n))
#define VFE780_WM_IMAGE_CFG_DEFAULT   0xFFFFU
#define VFE780_BUS_WM_IMAGE_CFG_2(n)  (VFE780_LITE_BUS_BASE + 0x214U + 0x100U * (n))
#define VFE780_BUS_WM_PACKER_CFG(n)   (VFE780_LITE_BUS_BASE + 0x218U + 0x100U * (n))
#define VFE780_BUS_WM_IRQ_SUB_PER(n)  (VFE780_LITE_BUS_BASE + 0x230U + 0x100U * (n))
#define VFE780_BUS_WM_IRQ_SUB_PAT(n)  (VFE780_LITE_BUS_BASE + 0x234U + 0x100U * (n))
#define VFE780_BUS_WM_FRAMEDROP_PER(n) (VFE780_LITE_BUS_BASE + 0x238U + 0x100U * (n))
#define VFE780_BUS_WM_FRAMEDROP_PAT(n) (VFE780_LITE_BUS_BASE + 0x23CU + 0x100U * (n))
#define VFE780_BUS_WM_MMU_PREF_CFG(n) (VFE780_LITE_BUS_BASE + 0x260U + 0x100U * (n))
#define VFE780_BUS_WM_MMU_PREF_MAX(n) (VFE780_LITE_BUS_BASE + 0x264U + 0x100U * (n))

#define VFE780_MAX_PA                 0x0000010000000000ULL /* 40-bit PA (pa >> 8 in 32-bit reg) */

/* Return 0 on success, negative on invalid alignment/address (>40-bit or not 256B-aligned) */
int  qcom_cam_vfe_wm_start(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm,
                           uint64_t initial_pa, uint32_t stride, uint32_t height);
int  qcom_cam_vfe_wm_update(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm, uint64_t pa);
void qcom_cam_vfe_wm_stop(const QcomCamOps *ops, uint32_t vfe_region, uint8_t wm);

/* Ensure APPS SMMU (0x15000000) maps CAMSS SIDs 0x800 and 0x820 as unmasked
 * identity pass-through entries using a free low context bank (below USB/TZ/HYP).
 * Returns 0 on success (with *out_cb set to context bank index or sentinel >= 0xFFFFFFFD),
 * < 0 on invalid geometry, address-width violation, readback mismatch, or conflict. */
#define QCOM_CAM_SMMU_GLOBAL_BYPASS   0xFFFFFFFEU
#define QCOM_CAM_SMMU_ALREADY_MAPPED  0xFFFFFFFDU
int  qcom_cam_smmu_ensure_bypass_range(const QcomCamOps *ops, uint64_t dma_pa,
                                       uint64_t dma_bytes, uint32_t *out_cb);
int  qcom_cam_smmu_ensure_bypass(const QcomCamOps *ops, uint32_t *out_cb);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_CAM_VFE_H */
