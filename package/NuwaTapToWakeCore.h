// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure C Tap-to-Wake state machine for Xiaomi 13 Pro (nuwa) ST FTM5 touch controller.
// Supports mode=0 (off), mode=1 (single tap), and mode=2 (double tap, 450 ms / 144x320 gap).
// Coordinates are native nuwa panel coordinates [0, 1440) x [0, 3200).
#ifndef NUWA_TAP_TO_WAKE_CORE_H
#define NUWA_TAP_TO_WAKE_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_TTW_GRACE_NS       600000000ULL   /* 600 ms post-sleep grace */
#define NUWA_TTW_DEBOUNCE_NS    1200000000ULL  /* 1200 ms post-wake cooldown */
#define NUWA_TTW_MIN_TAP_NS     15000000ULL    /* 15 ms min hold */
#define NUWA_TTW_MAX_TAP_NS     300000000ULL   /* 300 ms max hold */
#define NUWA_TTW_DOUBLE_GAP_NS  450000000ULL   /* 450 ms max gap between tap 1 lift and tap 2 down */

#define NUWA_TTW_X_MAX          1440
#define NUWA_TTW_Y_MAX          3200
#define NUWA_TTW_MAX_DX         72             /* 5% of 1440 single-tap drift */
#define NUWA_TTW_MAX_DY         160            /* 5% of 3200 single-tap drift */
#define NUWA_TTW_DOUBLE_DX      144            /* 10% of 1440 inter-tap distance */
#define NUWA_TTW_DOUBLE_DY      320            /* 10% of 3200 inter-tap distance */
#define NUWA_TTW_EDGE_X         50             /* ~3.5% bezel margin */
#define NUWA_TTW_EDGE_Y         112            /* ~3.5% bezel margin */

typedef struct {
    uint8_t enabled;
    uint8_t required_taps; /* 1 = single tap, 2 = double tap */
    uint8_t asleep;
    uint8_t had_contacts_at_sleep;
    uint8_t tap_active;
    uint8_t tap_invalid;
    uint8_t tap1_valid;
    int32_t tap_down_x;
    int32_t tap_down_y;
    int32_t tap1_x;
    int32_t tap1_y;
    uint64_t tap_down_ns;
    uint64_t tap1_up_ns;
    uint64_t sleep_entered_ns;
    uint64_t last_wake_ns;
    uint32_t wake_pulses;
    uint32_t suppressed_reports;
} nuwa_ttw_state_t;

typedef enum {
    NUWA_TTW_PASS_THROUGH = 0,
    NUWA_TTW_SUPPRESS = 1,
    NUWA_TTW_WAKE = 2,
} nuwa_ttw_action_t;

static inline int32_t nuwa_ttw_abs32(int32_t v) {
    return (v < 0) ? -v : v;
}

static inline void nuwa_ttw_reset_candidate(nuwa_ttw_state_t *st) {
    st->tap_active = 0u;
    st->tap_invalid = 0u;
    st->tap_down_x = 0;
    st->tap_down_y = 0;
    st->tap_down_ns = 0u;
}

static inline void nuwa_ttw_reset_double(nuwa_ttw_state_t *st) {
    st->tap1_valid = 0u;
    st->tap1_x = 0;
    st->tap1_y = 0;
    st->tap1_up_ns = 0u;
}

static inline void nuwa_ttw_init(nuwa_ttw_state_t *st, uint8_t mode) {
    if (!st) return;
    st->enabled = mode ? 1u : 0u;
    st->required_taps = (mode >= 2u) ? 2u : 1u;
    st->asleep = 0u;
    st->had_contacts_at_sleep = 0u;
    nuwa_ttw_reset_candidate(st);
    nuwa_ttw_reset_double(st);
    st->sleep_entered_ns = 0u;
    st->last_wake_ns = 0u;
    st->wake_pulses = 0u;
    st->suppressed_reports = 0u;
}

static inline void nuwa_ttw_on_controller_reset(nuwa_ttw_state_t *st) {
    if (!st) return;
    nuwa_ttw_reset_candidate(st);
    nuwa_ttw_reset_double(st);
}

static inline void nuwa_ttw_sync_contacts_at_sleep(nuwa_ttw_state_t *st, uint32_t current_contacts) {
    if (!st || !st->asleep) return;
    st->had_contacts_at_sleep = current_contacts ? 1u : 0u;
    nuwa_ttw_reset_candidate(st);
    nuwa_ttw_reset_double(st);
}

static inline void nuwa_ttw_on_display_power(nuwa_ttw_state_t *st, uint8_t on, uint64_t now_ns, uint32_t current_contacts) {
    if (!st) return;
    if (on) {
        st->asleep = 0u;
        st->had_contacts_at_sleep = 0u;
        nuwa_ttw_reset_candidate(st);
        nuwa_ttw_reset_double(st);
    } else if (!st->asleep) {
        st->asleep = 1u;
        st->sleep_entered_ns = now_ns;
        st->had_contacts_at_sleep = current_contacts ? 1u : 0u;
        nuwa_ttw_reset_candidate(st);
        nuwa_ttw_reset_double(st);
    }
}

static inline int nuwa_ttw_point_in_interior(int32_t x, int32_t y) {
    return (x >= NUWA_TTW_EDGE_X && x <= (NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X) &&
            y >= NUWA_TTW_EDGE_Y && y <= (NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y));
}

static inline nuwa_ttw_action_t nuwa_ttw_on_touch_xy(nuwa_ttw_state_t *st,
                                                     uint32_t prev_contacts,
                                                     uint32_t new_contacts,
                                                     int32_t x,
                                                     int32_t y,
                                                     uint64_t now_ns) {
    if (!st || !st->asleep) return NUWA_TTW_PASS_THROUGH;
    st->suppressed_reports++;

    if (st->had_contacts_at_sleep) {
        if (new_contacts == 0u) {
            st->had_contacts_at_sleep = 0u;
            nuwa_ttw_reset_candidate(st);
            nuwa_ttw_reset_double(st);
        }
        return NUWA_TTW_SUPPRESS;
    }

    if (!st->enabled) {
        if (new_contacts == 0u) {
            nuwa_ttw_reset_candidate(st);
            nuwa_ttw_reset_double(st);
        }
        return NUWA_TTW_SUPPRESS;
    }

    /* Multi-finger / palm invalidates both active tap and pending first tap. */
    if (new_contacts > 1u) {
        st->tap_active = 0u;
        st->tap_invalid = 1u;
        nuwa_ttw_reset_double(st);
        return NUWA_TTW_SUPPRESS;
    }

    if (prev_contacts == 0u && new_contacts == 1u) {
        nuwa_ttw_reset_candidate(st);
        if (now_ns < st->sleep_entered_ns || (now_ns - st->sleep_entered_ns) < NUWA_TTW_GRACE_NS) {
            st->tap_invalid = 1u;
            nuwa_ttw_reset_double(st);
            return NUWA_TTW_SUPPRESS;
        }
        if (st->last_wake_ns != 0u && now_ns >= st->last_wake_ns &&
            (now_ns - st->last_wake_ns) < NUWA_TTW_DEBOUNCE_NS) {
            st->tap_invalid = 1u;
            nuwa_ttw_reset_double(st);
            return NUWA_TTW_SUPPRESS;
        }
        if (!nuwa_ttw_point_in_interior(x, y)) {
            st->tap_invalid = 1u;
            nuwa_ttw_reset_double(st);
            return NUWA_TTW_SUPPRESS;
        }
        st->tap_active = 1u;
        st->tap_down_x = x;
        st->tap_down_y = y;
        st->tap_down_ns = now_ns;
        return NUWA_TTW_SUPPRESS;
    }

    if (new_contacts == 1u) {
        if (st->tap_active && !st->tap_invalid) {
            if (nuwa_ttw_abs32(x - st->tap_down_x) > NUWA_TTW_MAX_DX ||
                nuwa_ttw_abs32(y - st->tap_down_y) > NUWA_TTW_MAX_DY ||
                now_ns < st->tap_down_ns ||
                (now_ns - st->tap_down_ns) > NUWA_TTW_MAX_TAP_NS) {
                st->tap_active = 0u;
                st->tap_invalid = 1u;
                nuwa_ttw_reset_double(st);
            }
        }
        return NUWA_TTW_SUPPRESS;
    }

    const uint8_t valid = (st->tap_active && !st->tap_invalid) ? 1u : 0u;
    const uint64_t down_ns = st->tap_down_ns;
    const int32_t tap_x = st->tap_down_x;
    const int32_t tap_y = st->tap_down_y;
    nuwa_ttw_reset_candidate(st);
    if (!valid || now_ns < down_ns) return NUWA_TTW_SUPPRESS;
    const uint64_t dur = now_ns - down_ns;
    if (dur < NUWA_TTW_MIN_TAP_NS || dur > NUWA_TTW_MAX_TAP_NS) {
        return NUWA_TTW_SUPPRESS;
    }
    if (st->last_wake_ns != 0u && now_ns >= st->last_wake_ns &&
        (now_ns - st->last_wake_ns) < NUWA_TTW_DEBOUNCE_NS) {
        nuwa_ttw_reset_double(st);
        return NUWA_TTW_SUPPRESS;
    }

    if (st->required_taps >= 2u) {
        const int second_match = st->tap1_valid &&
            down_ns >= st->tap1_up_ns &&
            (down_ns - st->tap1_up_ns) <= NUWA_TTW_DOUBLE_GAP_NS &&
            nuwa_ttw_abs32(tap_x - st->tap1_x) <= NUWA_TTW_DOUBLE_DX &&
            nuwa_ttw_abs32(tap_y - st->tap1_y) <= NUWA_TTW_DOUBLE_DY;
        if (!second_match) {
            st->tap1_valid = 1u;
            st->tap1_x = tap_x;
            st->tap1_y = tap_y;
            st->tap1_up_ns = now_ns;
            return NUWA_TTW_SUPPRESS;
        }
        nuwa_ttw_reset_double(st);
    }

    st->last_wake_ns = now_ns;
    st->wake_pulses++;
    return NUWA_TTW_WAKE;
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_TAP_TO_WAKE_CORE_H */
