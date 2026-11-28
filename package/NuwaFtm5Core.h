// SPDX-License-Identifier: BSD-2-Clause-Patent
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
};

struct nuwa_ftm5_state {
    uint32_t active_mask;
    int slot_x[NUWA_FTM5_MAX_SLOTS];
    int slot_y[NUWA_FTM5_MAX_SLOTS];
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

#endif
