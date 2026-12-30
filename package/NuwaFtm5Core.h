// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure event decoder and HID coordinate scaler for Xiaomi 13 Pro (nuwa) ST FTM5 touch controller.
#ifndef NUWA_FTM5_CORE_H
#define NUWA_FTM5_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum {
    NUWA_FTM5_MAX_SLOTS = 10,
    NUWA_FTM5_MAX_EVENTS = 32,
    NUWA_FTM5_SUPER_MAX_X = 14400,
    NUWA_FTM5_SUPER_MAX_Y = 32000,
    NUWA_FTM5_STD_MAX_X = 1440,
    NUWA_FTM5_STD_MAX_Y = 3200,
    NUWA_FTM5_HID_MAX_X = 30480,
    NUWA_FTM5_HID_MAX_Y = 20320,
    NUWA_FTM5_CHIP_ID_0 = 0x36,
    NUWA_FTM5_HEALTH_IDLE_TICKS = 2500, /* ~10s at 4ms awake idle poll */
    NUWA_FTM5_STUCK_IRQ_LIMIT = 64,     /* ~256ms of IRQ-low with empty FIFO */
    NUWA_FTM5_RECOVER_COOLDOWN = 500,   /* ~2s minimum between watchdog recoveries */
};

/* SM8550 apps RSC: TCS 0/1 belong to WLAN/ADSP, 2 is shared active, 3 is sleep.
 * Only the ADSP interrupt is serviced; touch must never enable bit 2. */
#define NUWA_FTM5_RPMH_TCS 2u

static inline uint32_t nuwa_ftm5_irq_enable(uint32_t current) {
    return current & ~(1u << NUWA_FTM5_RPMH_TCS);
}

static inline int nuwa_ftm5_tcs_idle(uint32_t status, uint32_t control, uint32_t enabled) {
    return (status & 1u) && !control && !enabled;
}

enum nuwa_ftm5_recover_tier {
    NUWA_FTM5_TIER_REARM = 0,
    NUWA_FTM5_TIER_SPI4 = 1,
    NUWA_FTM5_TIER_RESET = 2,
    NUWA_FTM5_TIER_RPMH_RESET = 3,
    NUWA_FTM5_TIER_FAILED = 0xff,
};

struct nuwa_ftm5_watchdog {
    uint32_t health_ticks;
    uint32_t empty_irq_reads;
    uint32_t cooldown_ticks;
};

struct nuwa_ftm5_state {
    uint32_t active_mask;
    int slot_x[NUWA_FTM5_MAX_SLOTS];
    int slot_y[NUWA_FTM5_MAX_SLOTS];
    int slot_raw_x[NUWA_FTM5_MAX_SLOTS];  /* native panel space [0, 1440), for tap-to-wake */
    int slot_raw_y[NUWA_FTM5_MAX_SLOTS];  /* native panel space [0, 3200), for tap-to-wake */
    int super_res;
    int flip_x;
    int flip_y;
};

static inline void nuwa_ftm5_init(struct nuwa_ftm5_state *st, int super_res, int flip_x, int flip_y) {
    memset(st, 0, sizeof(*st));
    st->super_res = super_res ? 1 : 0;
    st->flip_x = flip_x ? 1 : 0;
    st->flip_y = flip_y ? 1 : 0;
}

static inline int nuwa_ftm5_scale(unsigned raw, unsigned raw_max, unsigned hid_max, int flip) {
    if (raw_max < 2 || hid_max < 2) return 0;
    if (raw >= raw_max) raw = raw_max - 1;
    if (flip) raw = (raw_max - 1) - raw;
    return (int)(((uint64_t)raw * (uint64_t)(hid_max - 1)) / (uint64_t)(raw_max - 1));
}

// Decode one 8-byte ST FTM5 FIFO event. Returns 1 if active contact state changed, 0 otherwise.
static inline int nuwa_ftm5_process_event(struct nuwa_ftm5_state *st, const uint8_t e[8], int *need_reset_out) {
    if (e[0] == 0x00u || e[0] == 0xffu) return 0;
    if (e[0] == 0x03u) {
        if (need_reset_out) *need_reset_out = 1;
        const int had_active = st->active_mask != 0u;
        st->active_mask = 0u;
        return had_active ? 1 : 0;
    }
    const uint8_t hi = (uint8_t)(e[0] & 0xf0u);
    if (hi == 0x10u || hi == 0x20u) {
        const unsigned ttype = (unsigned)(e[1] & 0x0fu);
        const unsigned tid = (unsigned)((e[1] >> 4) & 0x0fu);
        if (tid >= NUWA_FTM5_MAX_SLOTS || (ttype != 1u && ttype != 2u && ttype != 4u)) return 0;
        unsigned rx = 0, ry = 0, mx = 0, my = 0;
        if (st->super_res) {
            rx = ((unsigned)e[3] << 8) | (unsigned)e[2];
            ry = ((unsigned)e[5] << 8) | (unsigned)e[4];
            mx = NUWA_FTM5_SUPER_MAX_X;
            my = NUWA_FTM5_SUPER_MAX_Y;
        } else {
            rx = (((unsigned)e[3] & 0x0fu) << 8) | (unsigned)e[2];
            ry = ((unsigned)e[4] << 4) | (((unsigned)e[3] >> 4) & 0x0fu);
            mx = NUWA_FTM5_STD_MAX_X;
            my = NUWA_FTM5_STD_MAX_Y;
        }
        const int hx = nuwa_ftm5_scale(rx, mx, NUWA_FTM5_HID_MAX_X, st->flip_x);
        const int hy = nuwa_ftm5_scale(ry, my, NUWA_FTM5_HID_MAX_Y, st->flip_y);
        // Native 1440x3200 panel coordinates for tap-to-wake: super-res 14400x32000 is divided by 10.
        unsigned px = st->super_res ? (rx / 10u) : rx;
        unsigned py = st->super_res ? (ry / 10u) : ry;
        if (px >= NUWA_FTM5_STD_MAX_X) px = NUWA_FTM5_STD_MAX_X - 1u;
        if (py >= NUWA_FTM5_STD_MAX_Y) py = NUWA_FTM5_STD_MAX_Y - 1u;
        if (st->flip_x) px = (NUWA_FTM5_STD_MAX_X - 1u) - px;
        if (st->flip_y) py = (NUWA_FTM5_STD_MAX_Y - 1u) - py;
        st->slot_raw_x[tid] = (int)px;
        st->slot_raw_y[tid] = (int)py;
        const uint32_t bit = 1u << tid;
        if (!(st->active_mask & bit) || st->slot_x[tid] != hx || st->slot_y[tid] != hy) {
            st->slot_x[tid] = hx;
            st->slot_y[tid] = hy;
            st->active_mask |= bit;
            return 1;
        }
        return 0;
    }
    if (hi == 0x30u) {
        // FOD-only release while a normal contact remains active does not lift fingers.
        if (e[1] == 0xb5u && st->active_mask != 0u) return 0;
        const unsigned tid = (unsigned)((e[1] >> 4) & 0x0fu);
        if (tid < NUWA_FTM5_MAX_SLOTS) {
            const uint32_t bit = 1u << tid;
            if (st->active_mask & bit) {
                st->active_mask &= ~bit;
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

// Clear all active slots (e.g. before display sleep or controller reset). Returns 1 if any contact was active.
static inline int nuwa_ftm5_clear_contacts(struct nuwa_ftm5_state *st) {
    if (!st || st->active_mask == 0u) return 0;
    st->active_mask = 0u;
    return 1;
}

static inline int nuwa_ftm5_chip_id_ok(uint8_t id0) {
    return id0 == (uint8_t)NUWA_FTM5_CHIP_ID_0;
}

static inline void nuwa_ftm5_watchdog_reset(struct nuwa_ftm5_watchdog *wd, uint32_t cooldown) {
    if (!wd) return;
    wd->health_ticks = 0u;
    wd->empty_irq_reads = 0u;
    wd->cooldown_ticks = cooldown;
}

// Advance awake watchdog by one poll tick. Returns:
//   0 = no action, 1 = lightweight chip-ID health check, 2 = stuck-IRQ force re-arm/recovery.
static inline int nuwa_ftm5_watchdog_tick(struct nuwa_ftm5_watchdog *wd, int has_active, int got_event, int irq_low_empty) {
    if (!wd) return 0;
    if (wd->cooldown_ticks > 0u) --wd->cooldown_ticks;
    if (got_event || has_active) {
        wd->health_ticks = 0u;
        wd->empty_irq_reads = 0u;
        return 0;
    }
    if (irq_low_empty) {
        if (++wd->empty_irq_reads >= (uint32_t)NUWA_FTM5_STUCK_IRQ_LIMIT && wd->cooldown_ticks == 0u) {
            nuwa_ftm5_watchdog_reset(wd, (uint32_t)NUWA_FTM5_RECOVER_COOLDOWN);
            return 2;
        }
    } else {
        wd->empty_irq_reads = 0u;
    }
    if (++wd->health_ticks >= (uint32_t)NUWA_FTM5_HEALTH_IDLE_TICKS && wd->cooldown_ticks == 0u) {
        wd->health_ticks = 0u;
        return 1;
    }
    return 0;
}

// Pack active slots into contiguous arrays using 1-based tracking IDs (1..10).
static inline unsigned nuwa_ftm5_pack(const struct nuwa_ftm5_state *st, int *ids, int *xs, int *ys, unsigned max_out) {
    unsigned n = 0;
    for (unsigned tid = 0; tid < NUWA_FTM5_MAX_SLOTS && n < max_out; ++tid) {
        if (st->active_mask & (1u << tid)) {
            ids[n] = (int)(tid + 1u);
            xs[n] = st->slot_x[tid];
            ys[n] = st->slot_y[tid];
            ++n;
        }
    }
    return n;
}

// Pack active slots' native 1440x3200 panel coordinates (same slot order as nuwa_ftm5_pack).
static inline unsigned nuwa_ftm5_pack_raw(const struct nuwa_ftm5_state *st, int *raw_x, int *raw_y, unsigned max_out) {
    unsigned n = 0;
    for (unsigned tid = 0; tid < NUWA_FTM5_MAX_SLOTS && n < max_out; ++tid) {
        if (st->active_mask & (1u << tid)) {
            raw_x[n] = st->slot_raw_x[tid];
            raw_y[n] = st->slot_raw_y[tid];
            ++n;
        }
    }
    return n;
}

#endif
