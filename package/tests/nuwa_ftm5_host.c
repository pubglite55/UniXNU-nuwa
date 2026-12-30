// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host unit tests for NuwaFtm5Core.h (event decoding, contact clearing, and standby/watchdog logic).
#include <assert.h>
#include <stdio.h>
#include "NuwaFtm5Core.h"

static void test_event_decode_and_clear(void) {
    struct nuwa_ftm5_state st;
    nuwa_ftm5_init(&st, 1, 0, 0);
    int need_reset = 0;

    // Enter finger id=0 (slot 0), ttype=1, super-res (7200, 16000) -> mid-screen
    const uint8_t enter0[8] = {0x10u, 0x01u, 0x20u, 0x1cu, 0x80u, 0x3eu, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, enter0, &need_reset) == 1);
    assert(need_reset == 0);
    assert(st.active_mask == 1u);

    int ids[NUWA_FTM5_MAX_SLOTS], xs[NUWA_FTM5_MAX_SLOTS], ys[NUWA_FTM5_MAX_SLOTS];
    assert(nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS) == 1u);
    assert(ids[0] == 1);
    assert(xs[0] > 15000 && xs[0] < 15500);
    assert(ys[0] > 10000 && ys[0] < 10300);

    // Clearing contacts on display sleep returns 1 once, then 0 when already empty.
    assert(nuwa_ftm5_clear_contacts(&st) == 1);
    assert(st.active_mask == 0u);
    assert(nuwa_ftm5_clear_contacts(&st) == 0);
    assert(nuwa_ftm5_pack(&st, ids, xs, ys, NUWA_FTM5_MAX_SLOTS) == 0u);

    // Controller reset event (0x03) sets need_reset and drops active contacts.
    assert(nuwa_ftm5_process_event(&st, enter0, &need_reset) == 1);
    const uint8_t rst_evt[8] = {0x03u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u};
    assert(nuwa_ftm5_process_event(&st, rst_evt, &need_reset) == 1);
    assert(need_reset == 1);
    assert(st.active_mask == 0u);
}

static void test_chip_id_and_watchdog(void) {
    assert(nuwa_ftm5_chip_id_ok(0x36u) == 1);
    assert(nuwa_ftm5_chip_id_ok(0x00u) == 0);
    assert(nuwa_ftm5_chip_id_ok(0xffu) == 0);

    struct nuwa_ftm5_watchdog wd = {0, 0, 0};

    // Active finger or incoming event keeps watchdog reset.
    for (int i = 0; i < NUWA_FTM5_HEALTH_IDLE_TICKS + 10; ++i) {
        assert(nuwa_ftm5_watchdog_tick(&wd, 1, 0, 0) == 0);
    }
    assert(wd.health_ticks == 0u && wd.empty_irq_reads == 0u);

    // Awake idle reaches periodic health check at NUWA_FTM5_HEALTH_IDLE_TICKS.
    for (int i = 0; i < NUWA_FTM5_HEALTH_IDLE_TICKS - 1; ++i) {
        assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 0) == 0);
    }
    assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 0) == 1);
    assert(wd.health_ticks == 0u);

    // Stuck IRQ-low with empty FIFO triggers force re-arm (action 2) after STUCK_IRQ_LIMIT ticks.
    for (int i = 0; i < NUWA_FTM5_STUCK_IRQ_LIMIT - 1; ++i) {
        assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 1) == 0);
    }
    assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 1) == 2);
    assert(wd.cooldown_ticks == NUWA_FTM5_RECOVER_COOLDOWN);

    // During cooldown, stuck IRQ does not re-trigger recovery.
    for (int i = 0; i < NUWA_FTM5_RECOVER_COOLDOWN - 1; ++i) {
        assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 1) == 0);
    }
    // First tick after cooldown expires fires recovery again if IRQ is still wedged.
    assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 1) == 2);

    // Non-empty IRQ or normal idle clears empty_irq_reads counter.
    nuwa_ftm5_watchdog_reset(&wd, 0u);
    for (int i = 0; i < NUWA_FTM5_STUCK_IRQ_LIMIT - 1; ++i) {
        assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 1) == 0);
    }
    assert(nuwa_ftm5_watchdog_tick(&wd, 0, 0, 0) == 0);
    assert(wd.empty_irq_reads == 0u);
}

static void test_rpmh_active_slot(void) {
    assert(NUWA_FTM5_RPMH_TCS == 2u);
    assert(nuwa_ftm5_irq_enable(0u) == 0u);
    assert(nuwa_ftm5_irq_enable(0xffffffffu) == 0xfffffffbu);
    assert(nuwa_ftm5_irq_enable(0x3u) == 0x3u);
    assert(nuwa_ftm5_tcs_idle(1u, 0u, 0u));
    assert(!nuwa_ftm5_tcs_idle(0u, 0u, 0u));
    assert(!nuwa_ftm5_tcs_idle(1u, 1u << 16, 0u));
    assert(!nuwa_ftm5_tcs_idle(1u, 0u, 1u));
}

int main(void) {
    test_rpmh_active_slot();
    test_event_decode_and_clear();
    test_chip_id_and_watchdog();
    printf("PASS: nuwa_ftm5_host\n");
    return 0;
}
