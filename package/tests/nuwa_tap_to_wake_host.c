// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host unit tests for NuwaTapToWakeCore.h (nuwa ST FTM5 tap-to-wake state machine, 1440x3200
// native panel coordinates) and the NuwaFtm5Core.h raw panel coordinate mapping.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "NuwaTapToWakeCore.h"
#include "NuwaFtm5Core.h"

#define TTW_MS  1000000ULL
#define TTW_SEC 1000000000ULL

static void test_awake_pass_through_and_sleep_arming(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 1u);
    assert(st.enabled == 1u && st.asleep == 0u);
    assert(st.wake_pulses == 0u && st.suppressed_reports == 0u);

    // Display awake: every report passes through untouched and is never counted as suppressed.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 1u * TTW_SEC) == NUWA_TTW_PASS_THROUGH);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 2u, 700, 1500, 1u * TTW_SEC + 10u * TTW_MS) == NUWA_TTW_PASS_THROUGH);
    assert(nuwa_ttw_on_touch_xy(&st, 2u, 0u, 700, 1500, 1u * TTW_SEC + 20u * TTW_MS) == NUWA_TTW_PASS_THROUGH);
    assert(st.suppressed_reports == 0u && st.wake_pulses == 0u && st.asleep == 0u);

    // A finger held while the display sleeps blocks tap arming until it fully lifts.
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 1u);
    assert(st.asleep == 1u && st.had_contacts_at_sleep == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720, 1600, 11u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(st.suppressed_reports == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 10u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.had_contacts_at_sleep == 0u && st.wake_pulses == 0u);

    // Wake resets to awake synchronously; reports pass through again.
    nuwa_ttw_on_display_power(&st, 1u, 12u * TTW_SEC, 0u);
    assert(st.asleep == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 12u * TTW_SEC) == NUWA_TTW_PASS_THROUGH);
}

static void test_tap_wake_debounce_and_grace(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 1u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);
    assert(st.asleep == 1u && st.had_contacts_at_sleep == 0u);

    // A tap during the 600 ms post-sleep grace window never arms.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 10u * TTW_SEC + 200u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 10u * TTW_SEC + 260u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);

    // First valid tap: down at 11.000 s, lift at 11.080 s -> one wake pulse.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 11u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u && st.tap_invalid == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720, 1600, 11u * TTW_SEC + 40u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 80u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 1u);
    assert(st.last_wake_ns == 11u * TTW_SEC + 80u * TTW_MS);

    // Second tap inside the 1200 ms debounce window is rejected (cannot re-lock the screen).
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 11u * TTW_SEC + 500u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 580u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u);

    // A tap after the debounce window wakes again.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 12u * TTW_SEC + 500u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 12u * TTW_SEC + 550u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 2u);
}

static void test_tap_duration_and_slop_bounds(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 1u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);

    // Too-short tap (< 15 ms) is rejected; exactly 15 ms is accepted.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 11u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 14u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 12u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 12u * TTW_SEC + 15u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 1u);

    // Long hold (> 300 ms) is rejected before and at lift.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 14u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720, 1600, 14u * TTW_SEC + 301u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 0u && st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 14u * TTW_SEC + 310u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u);

    // Slop boundary: dx == 72 (5% of 1440) still wakes; dx == 73 cancels the tap.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 16u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720 + NUWA_TTW_MAX_DX, 1600, 16u * TTW_SEC + 30u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u && st.tap_invalid == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720 + NUWA_TTW_MAX_DX, 1600, 16u * TTW_SEC + 60u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 2u);

    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 18u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720 + NUWA_TTW_MAX_DX + 1, 1600, 18u * TTW_SEC + 30u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720 + NUWA_TTW_MAX_DX + 1, 1600, 18u * TTW_SEC + 60u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 2u);

    // dy boundary: dy == 160 wakes; dy == 161 cancels.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1000, 20u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720, 1000 + NUWA_TTW_MAX_DY, 20u * TTW_SEC + 20u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1000 + NUWA_TTW_MAX_DY, 20u * TTW_SEC + 50u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 3u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1000, 22u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 1u, 720, 1000 + NUWA_TTW_MAX_DY + 1, 22u * TTW_SEC + 20u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1000 + NUWA_TTW_MAX_DY + 1, 22u * TTW_SEC + 50u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 3u);
}

static void test_interior_bounds_and_multitouch(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 1u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);
    uint64_t t = 11u * TTW_SEC;

    // Bezel/palm grips outside the interior are rejected.
    const int32_t edge_bad[6][2] = {
        {NUWA_TTW_EDGE_X - 1, 1600}, {NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X + 1, 1600},
        {720, NUWA_TTW_EDGE_Y - 1}, {720, NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y + 1},
        {-1, 1600}, {720, NUWA_TTW_Y_MAX},
    };
    for (unsigned i = 0; i < 6u; ++i) {
        const uint64_t down = t;
        assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, edge_bad[i][0], edge_bad[i][1], down) == NUWA_TTW_SUPPRESS);
        assert(st.tap_invalid == 1u && st.tap_active == 0u);
        assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, edge_bad[i][0], edge_bad[i][1], down + 60u * TTW_MS) == NUWA_TTW_SUPPRESS);
        assert(st.wake_pulses == 0u);
        t += 2u * TTW_SEC;
    }

    // Boundary coordinates exactly on the interior limit are accepted.
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, NUWA_TTW_EDGE_X, NUWA_TTW_EDGE_Y, t) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, NUWA_TTW_EDGE_X, NUWA_TTW_EDGE_Y, t + 40u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 1u);
    t += 2u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X, NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y, t) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X, NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y, t + 40u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 2u);

    // Multi-finger touch (0 -> 2) invalidates the gesture; returning to one finger and lifting never wakes.
    t += 2u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 2u, 720, 1600, t) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 0u && st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 2u, 1u, 720, 1600, t + 20u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 40u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 2u);

    // A second finger landing during a tap invalidates it until all contacts lift.
    t += 2u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, t) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 2u, 720, 1600, t + 20u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap_active == 0u && st.tap_invalid == 1u);
    assert(nuwa_ttw_on_touch_xy(&st, 2u, 1u, 720, 1600, t + 40u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 60u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 2u);
}

static void test_disabled_flag(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 0u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);
    assert(st.asleep == 1u && st.enabled == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 11u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 60u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u);
    assert(st.suppressed_reports == 2u);
}

static void test_raw_panel_coordinate_mapping(void) {
    struct nuwa_ftm5_state st;
    int need_reset = 0;

    // Super-resolution 14400x32000 event for centre (7200, 16000) maps to panel (720, 1600).
    nuwa_ftm5_init(&st, 1, 0, 0);
    const uint8_t super_enter[8] = {0x10u, 0x01u, 0x20u, 0x1cu, 0x80u, 0x3eu, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, super_enter, &need_reset) == 1);
    int raw_x[NUWA_FTM5_MAX_SLOTS], raw_y[NUWA_FTM5_MAX_SLOTS];
    assert(nuwa_ftm5_pack_raw(&st, raw_x, raw_y, NUWA_FTM5_MAX_SLOTS) == 1u);
    assert(raw_x[0] == 720 && raw_y[0] == 1600);
    assert(nuwa_ttw_point_in_interior(raw_x[0], raw_y[0]) == 1);

    // A corner event (super-res 14400, 32000 clamps to panel 1439, 3199) is outside the interior.
    nuwa_ftm5_init(&st, 1, 0, 0);
    const uint8_t corner[8] = {0x10u, 0x01u, 0x3fu, 0x38u, 0x00u, 0x7du, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, corner, &need_reset) == 1);
    assert(nuwa_ftm5_pack_raw(&st, raw_x, raw_y, NUWA_FTM5_MAX_SLOTS) == 1u);
    assert(raw_x[0] == 1439 && raw_y[0] == 3199);
    assert(nuwa_ttw_point_in_interior(raw_x[0], raw_y[0]) == 0);

    // Standard-resolution 1440x3200 event for (720, 1600) keeps the same native coordinates.
    nuwa_ftm5_init(&st, 0, 0, 0);
    const uint8_t std_enter[8] = {0x10u, 0x01u, 0xd0u, 0x02u, 0x64u, 0x00u, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, std_enter, &need_reset) == 1);
    assert(nuwa_ftm5_pack_raw(&st, raw_x, raw_y, NUWA_FTM5_MAX_SLOTS) == 1u);
    assert(raw_x[0] == 720 && raw_y[0] == 1600);

    // Horizontal flip mirrors the native X coordinate inside [0, 1440).
    nuwa_ftm5_init(&st, 1, 1, 1);
    assert(nuwa_ftm5_process_event(&st, super_enter, &need_reset) == 1);
    assert(nuwa_ftm5_pack_raw(&st, raw_x, raw_y, NUWA_FTM5_MAX_SLOTS) == 1u);
    assert(raw_x[0] == 1439 - 720 && raw_y[0] == 3199 - 1600);

    // Releasing the single contact leaves no packed entries.
    const uint8_t release[8] = {0x30u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, release, &need_reset) == 1);
    assert(nuwa_ftm5_pack_raw(&st, raw_x, raw_y, NUWA_FTM5_MAX_SLOTS) == 0u);
}

static void test_double_tap_and_reset(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 2u);
    assert(st.enabled == 1u && st.required_taps == 2u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);

    /* Single tap alone MUST NOT wake in mode=2. */
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, 11u * TTW_SEC) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, 11u * TTW_SEC + 60u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 0u && st.tap1_valid == 1u);

    /* Second tap within 450 ms and <= (144, 320) wakes. */
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720 + NUWA_TTW_DOUBLE_DX, 1600 - NUWA_TTW_DOUBLE_DY,
                                11u * TTW_SEC + 260u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720 + NUWA_TTW_DOUBLE_DX, 1600 - NUWA_TTW_DOUBLE_DY,
                                11u * TTW_SEC + 310u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 1u && st.tap1_valid == 0u);

    /* Second tap past 450 ms gap becomes a new tap1 instead of waking. */
    uint64_t t = 14u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, t) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 50u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, t + 510u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 560u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u && st.tap1_valid == 1u);

    /* Second tap too far spatially (> 144 dx) becomes new tap1 instead of waking. */
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720 + NUWA_TTW_DOUBLE_DX + 1, 1600, t + 700u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720 + NUWA_TTW_DOUBLE_DX + 1, 1600, t + 750u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u && st.tap1_valid == 1u);

    /* Controller reset clears pending tap1 so a following single tap does not wake. */
    nuwa_ttw_on_controller_reset(&st);
    assert(st.tap1_valid == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720 + NUWA_TTW_DOUBLE_DX + 1, 1600, t + 850u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720 + NUWA_TTW_DOUBLE_DX + 1, 1600, t + 900u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 1u && st.tap1_valid == 1u);

    /* Sync contacts at sleep blocks arming until lift. */
    nuwa_ttw_sync_contacts_at_sleep(&st, 1u);
    assert(st.had_contacts_at_sleep == 1u && st.tap1_valid == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 1000u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.had_contacts_at_sleep == 0u);
}

static void test_short_double_tap_and_minimum_hold(void) {
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 2u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);

    // Two 20 ms taps separated by 110 ms: both release edges must be seen, not coalesced
    // with their down edge into one idle snapshot. The second lift is the only wake pulse.
    const uint64_t t = 11u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, t) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 20u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.tap1_valid == 1u && st.wake_pulses == 0u);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 720, 1600, t + 130u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 720, 1600, t + 150u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 1u && st.tap1_valid == 0u);

    // A 16 ms double tap also clears the inclusive 15 ms threshold.
    const uint64_t u = t + 2u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 700, 1500, u) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 700, 1500, u + 16u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 700, 1500, u + 100u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 700, 1500, u + 116u * TTW_MS) == NUWA_TTW_WAKE);
    assert(st.wake_pulses == 2u);

    // Gap over 450 ms deliberately does not wake; using stale tap1 twice cannot wake.
    const uint64_t v = u + 2u * TTW_SEC;
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 700, 1500, v) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 700, 1500, v + 25u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 0u, 1u, 700, 1500, v + 480u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(nuwa_ttw_on_touch_xy(&st, 1u, 0u, 700, 1500, v + 505u * TTW_MS) == NUWA_TTW_SUPPRESS);
    assert(st.wake_pulses == 2u && st.tap1_valid == 1u);
}

static void test_batched_fifo_double_tap(void) {
    // Actual FTM5 event decoder + tap-to-wake machine over two FIFO reads. The first read
    // contains both down and up for tap 1; a caller that only inspects the final idle
    // snapshot would lose it. Feed each changed event, as touchThread now does.
    struct nuwa_ftm5_state fs;
    nuwa_ftm5_init(&fs, 1, 0, 0);
    int needReset = 0;
    const uint8_t enter[8] = {0x10u, 0x01u, 0x20u, 0x1cu, 0x80u, 0x3eu, 0x00u, 0x00u};
    const uint8_t release[8] = {0x30u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    nuwa_ttw_state_t st;
    nuwa_ttw_init(&st, 2u);
    nuwa_ttw_on_display_power(&st, 0u, 10u * TTW_SEC, 0u);
    uint32_t contacts = 0u;
    uint32_t pulses = 0u;
    for (unsigned tap = 0; tap < 2u; ++tap) {
        const uint64_t down = 11u * TTW_SEC + tap * 130u * TTW_MS;
        // Down and up are both processed from the same FIFO snapshot/poll interval.
        if (nuwa_ftm5_process_event(&fs, enter, &needReset)) {
            int ids[NUWA_FTM5_MAX_SLOTS], xs[NUWA_FTM5_MAX_SLOTS], ys[NUWA_FTM5_MAX_SLOTS];
            const uint32_t next = nuwa_ftm5_pack(&fs, ids, xs, ys, NUWA_FTM5_MAX_SLOTS);
            int rx[NUWA_FTM5_MAX_SLOTS] = {}, ry[NUWA_FTM5_MAX_SLOTS] = {};
            (void)nuwa_ftm5_pack_raw(&fs, rx, ry, NUWA_FTM5_MAX_SLOTS);
            if (nuwa_ttw_on_touch_xy(&st, contacts, next, rx[0], ry[0], down) == NUWA_TTW_WAKE) ++pulses;
            contacts = next;
        }
        if (nuwa_ftm5_process_event(&fs, release, &needReset)) {
            if (nuwa_ttw_on_touch_xy(&st, contacts, 0u, 720, 1600, down + 20u * TTW_MS) == NUWA_TTW_WAKE) ++pulses;
            contacts = 0u;
        }
    }
    assert(pulses == 1u && st.wake_pulses == 1u && needReset == 0);
}

int main(void) {
    test_awake_pass_through_and_sleep_arming();
    test_tap_wake_debounce_and_grace();
    test_tap_duration_and_slop_bounds();
    test_interior_bounds_and_multitouch();
    test_disabled_flag();
    test_raw_panel_coordinate_mapping();
    test_double_tap_and_reset();
    test_short_double_tap_and_minimum_hold();
    test_batched_fifo_double_tap();
    printf("PASS: nuwa_tap_to_wake_host\n");
    return 0;
}
