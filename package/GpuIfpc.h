/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#ifndef SHENG_GPU_IFPC_H
#define SHENG_GPU_IFPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Adreno 740 (0x43050a01, "C510v2") Inter-Frame Power Collapse (IFPC) protocol
 * and power-up restore register list, derived verbatim from the pinned
 * ianchb/sm8550-mainline @ 42f3b40c702abbc37c3a04c95af008cd283aeaf3 sources:
 *   - drivers/gpu/drm/msm/adreno/a6xx_catalog.c: a750_ifpc_reglist_regs (used
 *     by 0x43050a01), a7xx_pwrup_reglist_regs, a7xx_dyn_pwrup_reglist_regs
 *   - drivers/gpu/drm/msm/adreno/a6xx_gpu.c: fenced_write(), a7xx_patch_pwrup_reglist(),
 *     irq_poll_fence(), a6xx_irq(), a6xx_hw_init()
 *   - drivers/gpu/drm/msm/adreno/a6xx_gmu.c: a6xx_gmu_oob_bits[GMU_OOB_GPU_SET]
 *   - drivers/gpu/drm/msm/registers/adreno/{a6xx.xml,a6xx_gmu.xml} (A7XX) */

#define SHENG_A740_IFPC_REG_COUNT 58u
#define SHENG_A740_PWRUP_REG_COUNT 16u
#define SHENG_A740_DYN_REG_COUNT 2u
#define SHENG_A740_PWRUP_HEADER_BYTES 16u
#define SHENG_A740_PWRUP_TOTAL_BYTES \
    (SHENG_A740_PWRUP_HEADER_BYTES + \
     (SHENG_A740_IFPC_REG_COUNT + SHENG_A740_PWRUP_REG_COUNT) * 8u + \
     SHENG_A740_DYN_REG_COUNT * 12u)

/* GPU register dword offsets (a6xx.xml, A7XX variants). */
#define SHENG_A740_REG_CP_APERTURE_CNTL_HOST 0x00000a00u
#define SHENG_A740_REG_GRAS_NC_MODE_CNTL 0x00008602u
#define SHENG_A740_REG_RB_GMEM_SAVE_RESTORE 0x00008e50u
#define SHENG_A740_PIPE_NONE 0u
#define SHENG_A740_PIPE_BR (1u << 12)
#define SHENG_A740_PIPE_BV (2u << 12)

/* GMU core register dword offsets (a6xx_gmu.xml, A6XX-A7XX). */
#define SHENG_GMU_REG_GX_STATUS 0x1f8d0u
#define SHENG_GMU_GX_OFF_MASK 0x3u
#define SHENG_GMU_REG_KEEPALIVE 0x1f8c3u
#define SHENG_GMU_REG_AO_AHB_FENCE_CTRL 0x23b10u
#define SHENG_GMU_REG_AHB_FENCE_STATUS 0x23b13u
#define SHENG_GMU_REG_AHB_FENCE_STATUS_CLR 0x23b14u
#define SHENG_GMU_OOB_GPU_SET_REQ (1u << 30)
#define SHENG_GMU_OOB_GPU_SET_ACK (1u << 31)
#define SHENG_GMU_OOB_GPU_SET_CLR (1u << 31)

/* a750_ifpc_reglist_regs[] (58 dwords, assigned to 0x43050a01 in a6xx_catalog.c). */
static const uint32_t ShengA740IfpcRegs[SHENG_A740_IFPC_REG_COUNT] = {
    0x0000b608u, 0x0000b609u, 0x0000b60au, 0x0000b60bu, 0x0000b60cu, /* TPL1_BICUBIC_WEIGHTS_TABLE(0..4) */
    0x00000500u, /* RBBM_PERFCTR_CNTL */
    0x0000b604u, /* TPL1_NC_MODE_CNTL */
    0x0000ae02u, /* SP_NC_MODE_CNTL */
    0x00000843u, /* CP_DBG_ECO_CNTL */
    0x0000084fu, /* CP_PROTECT_CNTL */
    /* CP_PROTECT(0..47) */
    0x00000850u, 0x00000851u, 0x00000852u, 0x00000853u, 0x00000854u, 0x00000855u, 0x00000856u, 0x00000857u,
    0x00000858u, 0x00000859u, 0x0000085au, 0x0000085bu, 0x0000085cu, 0x0000085du, 0x0000085eu, 0x0000085fu,
    0x00000860u, 0x00000861u, 0x00000862u, 0x00000863u, 0x00000864u, 0x00000865u, 0x00000866u, 0x00000867u,
    0x00000868u, 0x00000869u, 0x0000086au, 0x0000086bu, 0x0000086cu, 0x0000086du, 0x0000086eu, 0x0000086fu,
    0x00000870u, 0x00000871u, 0x00000872u, 0x00000873u, 0x00000874u, 0x00000875u, 0x00000876u, 0x00000877u,
    0x00000878u, 0x00000879u, 0x0000087au, 0x0000087bu, 0x0000087cu, 0x0000087du, 0x0000087eu, 0x0000087fu,
};

/* a7xx_pwrup_reglist_regs[] (16 dwords, matches Adreno740/NativeAdrenoPwrupRegs.h). */
static const uint32_t ShengA740PwrupRegs[SHENG_A740_PWRUP_REG_COUNT] = {
    0x00000e09u, 0x00000e0au, /* UCHE_TRAP_BASE lo/hi */
    0x00000e07u, 0x00000e08u, /* UCHE_WRITE_THRU_BASE lo/hi */
    0x00000e0bu, 0x00000e0cu, /* UCHE_GMEM_RANGE_MIN lo/hi */
    0x00000e0du, 0x00000e0eu, /* UCHE_GMEM_RANGE_MAX lo/hi */
    0x00000e17u,              /* UCHE_CACHE_WAYS */
    0x00000e01u,              /* UCHE_MODE_CNTL */
    0x00008e08u,              /* RB_NC_MODE_CNTL */
    0x00008e28u,              /* RB_CMP_DBG_ECO_CNTL */
    0x00008e50u,              /* RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE */
    0x00000e3au,              /* UCHE_GBIF_GX_CONFIG */
    0x00000e19u,              /* UCHE_CLIENT_PF */
    0x0000b602u,              /* TPL1_DBG_ECO_CNTL1 */
};

struct sheng_gpu_ifpc_ops {
    int (*read_gpu)(void *cookie, uint32_t reg, uint32_t *value);
    int (*write_gpu)(void *cookie, uint32_t reg, uint32_t value);
    int (*read_gmu)(void *cookie, uint32_t gmu_dword, uint32_t *value);
    void (*barrier)(void *cookie);
    void (*delay_us)(void *cookie, uint32_t us);
};

/* Pack the A740 CP_ME_INIT power-up register list (ifpc=58, preemption=16, dynamic=2).
 * Matches Linux a7xx_patch_pwrup_reglist() and Adreno740 NativeAdrenoPwrupList::pack().
 * Returns 0 on success, -1 on invalid argument/capacity, -2 on MMIO I/O failure. */
static inline int sheng_gpu_ifpc_build_pwrup(
    int (*read_gpu)(void *, uint32_t, uint32_t *),
    int (*write_gpu)(void *, uint32_t, uint32_t),
    void *cookie,
    uint8_t *out,
    size_t capacity,
    size_t *written)
{
    if (!read_gpu || !write_gpu || !out || !written) return -1;
    *written = 0;
    if (capacity < SHENG_A740_PWRUP_TOTAL_BYTES) return -1;

    uint32_t ifpc_vals[SHENG_A740_IFPC_REG_COUNT];
    for (uint32_t i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
        ifpc_vals[i] = 0;
        if (read_gpu(cookie, ShengA740IfpcRegs[i], &ifpc_vals[i]) != 0) return -2;
    }

    uint32_t pwrup_vals[SHENG_A740_PWRUP_REG_COUNT];
    for (uint32_t i = 0; i < SHENG_A740_PWRUP_REG_COUNT; ++i) {
        pwrup_vals[i] = 0;
        if (read_gpu(cookie, ShengA740PwrupRegs[i], &pwrup_vals[i]) != 0) return -2;
    }

    const uint32_t pipes[SHENG_A740_DYN_REG_COUNT] = {SHENG_A740_PIPE_BR, SHENG_A740_PIPE_BV};
    uint32_t dyn_vals[SHENG_A740_DYN_REG_COUNT];
    for (uint32_t p = 0; p < SHENG_A740_DYN_REG_COUNT; ++p) {
        dyn_vals[p] = 0;
        if (write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, pipes[p]) != 0 ||
            read_gpu(cookie, SHENG_A740_REG_GRAS_NC_MODE_CNTL, &dyn_vals[p]) != 0) {
            (void)write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, SHENG_A740_PIPE_NONE);
            return -2;
        }
    }
    if (write_gpu(cookie, SHENG_A740_REG_CP_APERTURE_CNTL_HOST, SHENG_A740_PIPE_NONE) != 0) return -2;

    for (size_t b = 0; b < SHENG_A740_PWRUP_HEADER_BYTES; ++b) out[b] = 0;
    out[12] = (uint8_t)SHENG_A740_IFPC_REG_COUNT;
    out[13] = (uint8_t)SHENG_A740_PWRUP_REG_COUNT;
    out[14] = (uint8_t)(SHENG_A740_DYN_REG_COUNT & 0xffu);
    out[15] = (uint8_t)((SHENG_A740_DYN_REG_COUNT >> 8) & 0xffu);

    uint32_t *cursor = (uint32_t *)(void *)(out + SHENG_A740_PWRUP_HEADER_BYTES);
    for (uint32_t i = 0; i < SHENG_A740_IFPC_REG_COUNT; ++i) {
        *cursor++ = ShengA740IfpcRegs[i];
        *cursor++ = ifpc_vals[i];
    }
    for (uint32_t i = 0; i < SHENG_A740_PWRUP_REG_COUNT; ++i) {
        *cursor++ = ShengA740PwrupRegs[i];
        *cursor++ = pwrup_vals[i];
    }
    for (uint32_t p = 0; p < SHENG_A740_DYN_REG_COUNT; ++p) {
        *cursor++ = pipes[p];
        *cursor++ = SHENG_A740_REG_GRAS_NC_MODE_CNTL;
        *cursor++ = dyn_vals[p];
    }
    *written = SHENG_A740_PWRUP_TOTAL_BYTES;
    return 0;
}

/* Mainline Linux a6xx_gpu.c fenced_write(): writes a fenced GPU register (e.g. CP_RB_WPTR with
 * mask=BIT(0)) and polls GMU_AHB_FENCE_STATUS across two 1 ms windows (100 x 10 us each),
 * re-issuing the write whenever the drop bit is set while GMU wakes GX out of IFPC. */
static inline int sheng_gpu_ifpc_fenced_write(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie,
    uint32_t reg,
    uint32_t value,
    uint32_t drop_mask,
    uint32_t *retries_out)
{
    uint32_t retries = 0;
    if (retries_out) *retries_out = 0;
    if (!ops || !ops->write_gpu || !ops->read_gmu || !ops->barrier || !ops->delay_us || !drop_mask) return -1;

    for (unsigned round = 0; round < 2u; ++round) {
        if (ops->write_gpu(cookie, reg, value) != 0) {
            if (retries_out) *retries_out = retries;
            return -2;
        }
        ops->barrier(cookie);
        for (unsigned poll = 0; poll < 100u; ++poll) {
            uint32_t status = 0;
            if (ops->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &status) != 0) {
                if (retries_out) *retries_out = retries;
                return -2;
            }
            if ((status & drop_mask) == 0u) {
                if (retries_out) *retries_out = retries;
                return 0;
            }
            ++retries;
            ops->delay_us(cookie, 10u);
            if (poll + 1u < 100u) {
                if (ops->write_gpu(cookie, reg, value) != 0) {
                    if (retries_out) *retries_out = retries;
                    return -2;
                }
                ops->barrier(cookie);
            }
        }
    }
    if (retries_out) *retries_out = retries;
    return -3;
}

/* Mainline Linux a6xx_gpu.c irq_poll_fence(): after asserting GMU_GMU_PWR_COL_KEEPALIVE=1,
 * wait up to 100 us (1 us steps) for GMU_AO_AHB_FENCE_CTRL to read 0 before touching GX MMIO. */
static inline int sheng_gpu_ifpc_irq_poll_fence(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie)
{
    if (!ops || !ops->read_gmu || !ops->delay_us) return -1;
    for (unsigned poll = 0; poll < 100u; ++poll) {
        uint32_t ctrl = 0;
        if (ops->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &ctrl) != 0) return -2;
        if (ctrl == 0u) return 0;
        ops->delay_us(cookie, 1u);
    }
    return -3;
}

/* Unified runtime IFPC gate shared by the GMU startup vote/power-up list and the
 * HAL runtime paths (fenced CP_RB_WPTR, IRQ keepalive, load pause, MMIO rptr):
 * opt-in gpu-ifpc=1, GPU preemption enabled (gpu-preempt=1 or 2), and gpu-perf!=1.
 * Keeps GMU-side enable_ifpc and HAL-side IFPC handling in lockstep. */
static inline bool sheng_gpu_ifpc_runtime_enabled(bool wanted, unsigned preempt_mode, unsigned gpu_perf)
{
    return wanted && (preempt_mode == 1u || preempt_mode == 2u) && gpu_perf != 1u;
}

/* Load-gated IFPC keepalive thresholds: pause IFPC (hold GMU_OOB_GPU_SET) during active
 * 3D rendering so the 300 us GMU IFPC hysteresis does not collapse/restore GX between
 * back-to-back submits, and resume IFPC once completely idle at floor for >= 200 ms,
 * under sustained light compositor load (cur_level <= 2 && busy_pm < 80) for >= 500 ms,
 * or immediately on panel_off. */
#define SHENG_GPU_IFPC_PAUSE_LEVEL 5u
#define SHENG_GPU_IFPC_PAUSE_BUSY_PM 250u
#define SHENG_GPU_IFPC_RESUME_BUSY_PM 100u
#define SHENG_GPU_IFPC_RESUME_QUIET_NS 200000000ull
#define SHENG_GPU_IFPC_LIGHT_MAX_LEVEL 2u
#define SHENG_GPU_IFPC_LIGHT_BUSY_PM 80u
#define SHENG_GPU_IFPC_RESUME_LIGHT_NS 500000000ull

static inline int sheng_gpu_ifpc_should_pause_ex(
    unsigned cur_level,
    unsigned floor_level,
    uint32_t busy_pm,
    int active_render,
    int panel_off,
    uint64_t quiet_ns,
    uint64_t light_ns,
    int currently_paused)
{
    if (panel_off) return 0;
    if (!currently_paused) {
        return (active_render || cur_level >= SHENG_GPU_IFPC_PAUSE_LEVEL ||
                busy_pm >= SHENG_GPU_IFPC_PAUSE_BUSY_PM) ? 1 : 0;
    }
    if (!active_render && cur_level <= floor_level &&
        busy_pm < SHENG_GPU_IFPC_RESUME_BUSY_PM &&
        quiet_ns >= SHENG_GPU_IFPC_RESUME_QUIET_NS) {
        return 0;
    }
    if (!active_render && cur_level <= SHENG_GPU_IFPC_LIGHT_MAX_LEVEL &&
        busy_pm < SHENG_GPU_IFPC_LIGHT_BUSY_PM &&
        light_ns >= SHENG_GPU_IFPC_RESUME_LIGHT_NS) {
        return 0;
    }
    return 1;
}

static inline int sheng_gpu_ifpc_should_pause(
    unsigned cur_level,
    unsigned floor_level,
    uint32_t busy_pm,
    int active_render,
    int panel_off,
    uint64_t quiet_ns,
    int currently_paused)
{
    return sheng_gpu_ifpc_should_pause_ex(
        cur_level, floor_level, busy_pm, active_render, panel_off,
        quiet_ns, 0ull, currently_paused);
}

/* All transitions run under the IFPC lock. A holder owns one reference, not
 * the lock, across GX access. A failed SET (including ACK timeout) must be
 * unwound before a subsequent holder can attempt another SET. */
typedef struct sheng_gpu_ifpc_state {
    uint32_t oob_refcount;
    bool load_paused_oob;
} sheng_gpu_ifpc_state_t;

static inline int sheng_gpu_ifpc_oob_acquire_locked(
    sheng_gpu_ifpc_state_t *st, int (*set)(void *), void (*clear)(void *), void *cookie)
{
    if (!st || !set || !clear || st->oob_refcount == UINT32_MAX) return -1;
    if (st->oob_refcount == 0u && set(cookie) != 0) {
        clear(cookie);
        return -2;
    }
    ++st->oob_refcount;
    return 0;
}

static inline void sheng_gpu_ifpc_oob_release_locked(
    sheng_gpu_ifpc_state_t *st, void (*clear)(void *), void *cookie)
{
    if (st && clear && st->oob_refcount && --st->oob_refcount == 0u) clear(cookie);
}

/* A sticky drop reports a prior write; only live AO fence and power/clock
 * state can authorize GX MMIO after an acknowledged OOB. */
static inline int sheng_gpu_ifpc_gx_live_ready(
    const struct sheng_gpu_ifpc_ops *ops,
    void *cookie)
{
    if (!ops || !ops->read_gmu || !ops->delay_us) return -1;
    const int fence_rc = sheng_gpu_ifpc_irq_poll_fence(ops, cookie);
    if (fence_rc != 0) return fence_rc;
    uint32_t gx = SHENG_GMU_GX_OFF_MASK;
    if (ops->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &gx) != 0) return -2;
    if ((gx & SHENG_GMU_GX_OFF_MASK) != 0u) return -3;
    return 0;
}

struct sheng_gpu_ifpc_guard_ops {
    const struct sheng_gpu_ifpc_ops *base;
    int (*write_gmu)(void *, uint32_t, uint32_t);
    int (*oob_acquire)(void *);
    void (*oob_release)(void *);
};

/* CP_RB_WPTR alone can request auto-wake through a closed fence. The write
 * that triggered wake may have been discarded even if DROP reads clear.
 * Check both registers after every kick. Never W1C the preemption bit. */
static inline int sheng_gpu_ifpc_kick(const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie, uint32_t reg, uint32_t value, int retry)
{
    const struct sheng_gpu_ifpc_ops *base = ops->base;
    uint32_t status = 0, ctrl = 0;
    if (retry) {
        if (ops->write_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS_CLR, 1u)) return -2;
        base->barrier(cookie);
    }
    if (base->write_gpu(cookie, reg, value)) return -2;
    base->barrier(cookie);
    if (base->read_gmu(cookie, SHENG_GMU_REG_AHB_FENCE_STATUS, &status) ||
        base->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &ctrl)) return -2;
    return (status & 1u) || ctrl ? -3 : 0;
}

static inline int sheng_gpu_ifpc_fenced_write_safe(const struct sheng_gpu_ifpc_guard_ops *ops,
    void *cookie, uint32_t reg, uint32_t value, uint32_t *retries_out)
{
    if (retries_out) *retries_out = 0;
    if (!ops || !ops->base || !ops->write_gmu || !ops->base->write_gpu ||
        !ops->base->read_gmu || !ops->base->barrier || !ops->base->delay_us ||
        !ops->oob_acquire || !ops->oob_release) return -1;
    const struct sheng_gpu_ifpc_ops *base = ops->base;
    int rc = sheng_gpu_ifpc_kick(ops, cookie, reg, value, 0);
    uint32_t retries = 0;
    /* At most four 500 us auto-wake windows. Re-trigger on a slow wake;
     * if still gated at 2 ms, force an acknowledged wake before retrying. */
    for (unsigned round = 0; rc == -3 && round < 4u; ++round) {
        unsigned poll = 0;
        for (; poll < 50u; ++poll) {
            uint32_t ctrl = 0, gx = 0;
            if (base->read_gmu(cookie, SHENG_GMU_REG_AO_AHB_FENCE_CTRL, &ctrl) ||
                base->read_gmu(cookie, SHENG_GMU_REG_GX_STATUS, &gx)) return -2;
            if (!ctrl && !(gx & SHENG_GMU_GX_OFF_MASK)) break;
            base->delay_us(cookie, 10u);
        }
        if (round == 3u && poll == 50u) break;
        ++retries;
        if (retries_out) *retries_out = retries;
        rc = sheng_gpu_ifpc_kick(ops, cookie, reg, value, 1);
    }
    if (rc != -3) return rc;
    if (ops->oob_acquire(cookie)) return -3;
    for (unsigned attempt = 0; attempt < 2u && rc == -3; ++attempt) {
        rc = sheng_gpu_ifpc_gx_live_ready(base, cookie);
        if (rc != 0) break;
        ++retries;
        if (retries_out) *retries_out = retries;
        rc = sheng_gpu_ifpc_kick(ops, cookie, reg, value, 1);
    }
    ops->oob_release(cookie);
    return rc;
}

#endif /* SHENG_GPU_IFPC_H */
