/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Shared refcounted SM8550 multimedia RPMh rail helper (mmcx.lvl, mxc.lvl, MM1) for
 * QcomIris (VideoProbe) and QcomCamera. Pure-C refcount state machine is host-testable;
 * kernel implementation (VideoProbe.cpp) serializes APPS_RSC TCS 2 under AppsSmmuLock. */
#ifndef NUWA_MM_RAILS_H
#define NUWA_MM_RAILS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NUWA_MM_CLIENT_CAMERA = 1u << 0,
    NUWA_MM_CLIENT_VIDEO  = 1u << 1,
    NUWA_MM_CLIENT_MASK   = NUWA_MM_CLIENT_CAMERA | NUWA_MM_CLIENT_VIDEO,
    NUWA_MM_RAIL_MMCX     = 1u << 0,
    NUWA_MM_RAIL_MXC      = 1u << 1,
    NUWA_MM_RAIL_MM1      = 1u << 2,
    NUWA_MM_RAIL_DISPLAY_RETAINED = NUWA_MM_RAIL_MMCX | NUWA_MM_RAIL_MXC,
    NUWA_MM_RAIL_ALL      = NUWA_MM_RAIL_MMCX | NUWA_MM_RAIL_MXC | NUWA_MM_RAIL_MM1
};

typedef struct NuwaMmRailState {
    uint32_t clients_mask;
    uint32_t active_mask;
    uint32_t on_count;
    uint32_t off_count;
    uint32_t errors;
} NuwaMmRailState;

static inline int nuwa_mm_client_bit_valid(uint32_t client_bit)
{
    return client_bit != 0u &&
           (client_bit & ~NUWA_MM_CLIENT_MASK) == 0u &&
           (client_bit & (client_bit - 1u)) == 0u;
}

/* Encode SM8550 BCM_TCS_CMD for fixed/enable-mask BCM (MM1):
 *   vote_y != 0 -> commit=1, valid=1, vote_y (e.g. 0x60000001u)
 *   vote_y == 0 -> commit=1, valid=0, vote_x=0, vote_y=0 (0x40000000u) */
static inline uint32_t nuwa_mm_rail_bcm_cmd(uint32_t vote_y)
{
    return (1u << 30) | (vote_y ? ((1u << 29) | (vote_y & 0x3fffu)) : 0u);
}

/* Plan a client get():
 *   returns -1 if client_bit is invalid
 *   returns  0 if no hardware RPMh transaction is needed (already held or rails already ON)
 *   returns  1 if hardware power-on (0 -> 1 transition) must be performed, then commit via
 *              nuwa_mm_rail_commit_get(st, client_bit, hw_ok) */
static inline int nuwa_mm_rail_plan_get(NuwaMmRailState *st, uint32_t client_bit)
{
    if (!st || !nuwa_mm_client_bit_valid(client_bit)) return -1;
    if ((st->clients_mask & client_bit) != 0u) return 0;
    if (st->clients_mask != 0u) {
        st->clients_mask |= client_bit;
        return 0;
    }
    return 1;
}

static inline void nuwa_mm_rail_commit_get(NuwaMmRailState *st, uint32_t client_bit, int hw_ok)
{
    if (!st || !nuwa_mm_client_bit_valid(client_bit)) return;
    if (hw_ok) {
        st->clients_mask |= client_bit;
        st->active_mask = NUWA_MM_RAIL_ALL;
        st->on_count++;
    } else {
        st->errors++;
    }
}

/* Plan a client put():
 *   returns -1 if client_bit is invalid
 *   returns  0 if no hardware RPMh transaction is needed (not held or another client still active)
 *   returns  1 if hardware MM1 gate-off (1 -> 0 transition) must be performed, then commit via
 *              nuwa_mm_rail_commit_put(st, client_bit, hw_ok)
 *   MMCX/MXC remain retained (NUWA_MM_RAIL_DISPLAY_RETAINED) to keep MDSS/DSI0 alive. */
static inline int nuwa_mm_rail_plan_put(NuwaMmRailState *st, uint32_t client_bit)
{
    if (!st || !nuwa_mm_client_bit_valid(client_bit)) return -1;
    if ((st->clients_mask & client_bit) == 0u) return 0;
    const uint32_t next = st->clients_mask & ~client_bit;
    if (next != 0u) {
        st->clients_mask = next;
        return 0;
    }
    return 1;
}

static inline void nuwa_mm_rail_commit_put(NuwaMmRailState *st, uint32_t client_bit, int hw_ok)
{
    if (!st || !nuwa_mm_client_bit_valid(client_bit)) return;
    st->clients_mask &= ~client_bit;
    if (hw_ok) {
        st->active_mask = NUWA_MM_RAIL_DISPLAY_RETAINED;
        st->off_count++;
    } else {
        st->errors++;
    }
}

/* Kernel API (implemented in VideoProbe.cpp, serialized under AppsSmmuLock). */
int nuwa_mm_rail_get(uint32_t client_bit);
void nuwa_mm_rail_put(uint32_t client_bit);

#ifdef __cplusplus
}
#endif

#endif /* NUWA_MM_RAILS_H */
