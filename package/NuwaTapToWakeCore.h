// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure C Tap-to-Wake state machine for the Xiaomi 13 Pro (nuwa) ST FTM5 touch controller,
// adapted from the fuxi FuxiTapToWakeCore.h state machine (same 600 ms post-sleep grace,
// 1200 ms double-tap debounce and 15..300 ms tap duration window).
// Suppresses raw digitizer reports while the display is asleep and emits a single debounced
// wake pulse ONLY on a completed single-finger tap (press + lift within duration, slop, and
// interior-region bounds), rejecting swipes, long holds, palm/multi-finger touches, and bezel grips.
//
// Coordinates are native nuwa panel FTM5 coordinates in [0, 1440) x [0, 3200) (the controller's
// super-resolution 14400 x 32000 raw range divided by 10; see NuwaFtm5Core.h).
#ifndef NUWA_TAP_TO_WAKE_CORE_H
#define NUWA_TAP_TO_WAKE_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_TTW_GRACE_NS     600000000ULL   // 600 ms post-sleep grace (ignore lift/brush at lock)
#define NUWA_TTW_DEBOUNCE_NS  1200000000ULL  // 1200 ms cooldown (double-tap cannot re-lock screen)
#define NUWA_TTW_MIN_TAP_NS   15000000ULL    // 15 ms min hold (ignore 1-frame brush/noise)
#define NUWA_TTW_MAX_TAP_NS   300000000ULL   // 300 ms max hold (ignore long-press / pocket press)

// 1440 x 3200 native panel coordinates: ~5% axis slop cancels swipes; ~3.5% bezel margin rejects
// accidental side/palm grips. Scaled 1:1 from the fuxi 10800 x 24000 raw panel constants.
#define NUWA_TTW_X_MAX        1440
#define NUWA_TTW_Y_MAX        3200
#define NUWA_TTW_MAX_DX       72      // 5% of 1440
#define NUWA_TTW_MAX_DY       160     // 5% of 3200
#define NUWA_TTW_EDGE_X       50      // ~3.5% of 1440
#define NUWA_TTW_EDGE_Y       112     // ~3.5% of 3200

typedef struct {
    uint8_t enabled;
    uint8_t asleep;
    uint8_t had_contacts_at_sleep;
    uint8_t tap_active;
    uint8_t tap_invalid;
    int32_t tap_down_x;
    int32_t tap_down_y;
    uint64_t tap_down_ns;
    uint64_t sleep_entered_ns;
    uint64_t last_wake_ns;
    uint32_t wake_pulses;
    uint32_t suppressed_reports;
} nuwa_ttw_state_t;

typedef enum {
    NUWA_TTW_PASS_THROUGH = 0,  // Display awake: forward normal multitouch HID report
    NUWA_TTW_SUPPRESS = 1,      // Display asleep: drop digitizer report, do not wake
    NUWA_TTW_WAKE = 2,          // Display asleep: drop digitizer report AND emit wake pulse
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

static inline void nuwa_ttw_init(nuwa_ttw_state_t *st, uint8_t enabled) {
    if (!st) return;
    st->enabled = enabled ? 1u : 0u;
    st->asleep = 0u;
    st->had_contacts_at_sleep = 0u;
    nuwa_ttw_reset_candidate(st);
    st->sleep_entered_ns = 0u;
    st->last_wake_ns = 0u;
    st->wake_pulses = 0u;
    st->suppressed_reports = 0u;
}

static inline void nuwa_ttw_on_display_power(nuwa_ttw_state_t *st, uint8_t on, uint64_t now_ns, uint32_t current_contacts) {
    if (!st) return;
    if (on) {
        st->asleep = 0u;
        st->had_contacts_at_sleep = 0u;
        nuwa_ttw_reset_candidate(st);
    } else {
        if (!st->asleep) {
            st->asleep = 1u;
            st->sleep_entered_ns = now_ns;
            st->had_contacts_at_sleep = current_contacts ? 1u : 0u;
            nuwa_ttw_reset_candidate(st);
        }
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

    // Wait until any finger held during lock has fully lifted before arming tap-to-wake.
    if (st->had_contacts_at_sleep) {
        if (new_contacts == 0u) {
            st->had_contacts_at_sleep = 0u;
            nuwa_ttw_reset_candidate(st);
        }
        return NUWA_TTW_SUPPRESS;
    }

    if (!st->enabled) {
        if (new_contacts == 0u) nuwa_ttw_reset_candidate(st);
        return NUWA_TTW_SUPPRESS;
    }

    // Any multi-finger / palm touch immediately invalidates the gesture until all contacts lift.
    if (new_contacts > 1u) {
        st->tap_active = 0u;
        st->tap_invalid = 1u;
        return NUWA_TTW_SUPPRESS;
    }

    // Single-finger rising edge (0 -> 1): start tracking candidate tap, NEVER wake on touch-down.
    if (prev_contacts == 0u && new_contacts == 1u) {
        nuwa_ttw_reset_candidate(st);
        if (now_ns < st->sleep_entered_ns || (now_ns - st->sleep_entered_ns) < NUWA_TTW_GRACE_NS) {
            st->tap_invalid = 1u;
            return NUWA_TTW_SUPPRESS;
        }
        if (st->last_wake_ns != 0u && now_ns >= st->last_wake_ns &&
            (now_ns - st->last_wake_ns) < NUWA_TTW_DEBOUNCE_NS) {
            st->tap_invalid = 1u;
            return NUWA_TTW_SUPPRESS;
        }
        if (!nuwa_ttw_point_in_interior(x, y)) {
            st->tap_invalid = 1u;
            return NUWA_TTW_SUPPRESS;
        }
        st->tap_active = 1u;
        st->tap_down_x = x;
        st->tap_down_y = y;
        st->tap_down_ns = now_ns;
        return NUWA_TTW_SUPPRESS;
    }

    // Ongoing single-finger contact (1 -> 1): cancel immediately if finger moves (swipe) or holds too long.
    if (new_contacts == 1u) {
        if (st->tap_active && !st->tap_invalid) {
            if (nuwa_ttw_abs32(x - st->tap_down_x) > NUWA_TTW_MAX_DX ||
                nuwa_ttw_abs32(y - st->tap_down_y) > NUWA_TTW_MAX_DY ||
                now_ns < st->tap_down_ns ||
                (now_ns - st->tap_down_ns) > NUWA_TTW_MAX_TAP_NS) {
                st->tap_active = 0u;
                st->tap_invalid = 1u;
            }
        }
        return NUWA_TTW_SUPPRESS;
    }

    // Finger lifted (new_contacts == 0): commit wake ONLY if candidate tap stayed stationary and brief.
    const uint8_t valid = (st->tap_active && !st->tap_invalid) ? 1u : 0u;
    const uint64_t down_ns = st->tap_down_ns;
    nuwa_ttw_reset_candidate(st);
    if (!valid || now_ns < down_ns) return NUWA_TTW_SUPPRESS;
    const uint64_t dur = now_ns - down_ns;
    if (dur < NUWA_TTW_MIN_TAP_NS || dur > NUWA_TTW_MAX_TAP_NS) {
        return NUWA_TTW_SUPPRESS;
    }
    if (st->last_wake_ns != 0u && now_ns >= st->last_wake_ns &&
        (now_ns - st->last_wake_ns) < NUWA_TTW_DEBOUNCE_NS) {
        return NUWA_TTW_SUPPRESS;
    }
    st->last_wake_ns = now_ns;
    st->wake_pulses++;
    return NUWA_TTW_WAKE;
}

#ifdef __cplusplus
}
#endif

#endif  // NUWA_TAP_TO_WAKE_CORE_H
