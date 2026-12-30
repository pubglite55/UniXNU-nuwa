/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaHeadsetCore.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

static int no_actions(const NuwaHeadsetActions *a)
{
    return a->probe_fsa == 0 && a->fsa_write_count == 0 && a->gpio7_level == -1 &&
           a->mbhc_enable == 0 && a->hph_enable == 0 && a->rx_macro_enable == 0 &&
           a->headset_mic_enable == 0 && a->delay_ms == 0;
}

static void drive_to_present(NuwaHeadsetStateMachine *sm, NuwaHeadsetAccessory acc)
{
    NuwaHeadsetActions a;
    nuwa_headset_init(sm, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_step(sm, NuwaHeadsetEventNone, 0, &a) == 1 && a.probe_fsa == 1);
    CHECK(nuwa_headset_step(sm, NuwaHeadsetEventFsaReady, 0, &a) == 0 && no_actions(&a));
    CHECK(nuwa_headset_step(sm, acc == NuwaHeadsetAccessoryHeadset ? NuwaHeadsetEventInsertHeadset : NuwaHeadsetEventInsertHeadphone,
                            0, &a) == 0);
    CHECK(sm->state == NuwaHeadsetStateDebounceInsert);
    CHECK(nuwa_headset_step(sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_DEBOUNCE_INSERT_MS, &a) == 1);
    CHECK(sm->state == NuwaHeadsetStateSwitching && a.gpio7_level == 1 && a.fsa_write_count == 2);
    CHECK(nuwa_headset_step(sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_FSA_SETTLE_MS, &a) == 1);
    CHECK(a.rx_macro_enable == 1 && a.hph_enable == 1);
    CHECK(sm->state == (acc == NuwaHeadsetAccessoryHeadset ? NuwaHeadsetStatePresentHeadset : NuwaHeadsetStatePresentHeadphone));
}

int main(void)
{
    CHECK(NUWA_HEADSET_FSA_I2C_BASE == 0x00988000u && NUWA_HEADSET_FSA_I2C_ADDR == 0x42u);
    CHECK(NUWA_HEADSET_FSA_I2C_WRITE_ADDR == 0x84u && NUWA_HEADSET_FSA_I2C_READ_ADDR == 0x85u);
    CHECK(NUWA_HEADSET_GPIO_SBU_UART_EN == 7u && NUWA_HEADSET_WCD_RESET_GPIO == 108u);
    CHECK(NUWA_HEADSET_HAS_3P5MM_JACK == 0u && NUWA_HEADSET_USB_C_ANALOG_HW_VERIFIED == 0u);
    CHECK(NUWA_HEADSET_GPIO7_SHARED_WITH_SBU_UART == 1u && NUWA_HEADSET_RX_SWR_SHARED_WITH_HAPTICS == 1u);
    CHECK(NUWA_HEADSET_DEBOUNCE_INSERT_MS == 150u && NUWA_HEADSET_DEBOUNCE_REMOVE_MS == 200u);
    CHECK(NUWA_HEADSET_FSA_PROBE_MS == 20u && NUWA_HEADSET_FSA_SETTLE_MS == 10u && NUWA_HEADSET_RX_POWER_DOWN_MS == 20u);
    CHECK(NUWA_HEADSET_ERROR_RETRY_MS == 500u && NUWA_HEADSET_MBHC_POLL_MS == 100u);
    CHECK(strcmp(nuwa_headset_state_name(NuwaHeadsetStateBlocked), "blocked") == 0);
    CHECK(strcmp(nuwa_headset_state_name(NuwaHeadsetStatePresentHeadphone), "present-headphone") == 0);
    CHECK(strcmp(nuwa_headset_state_name(NuwaHeadsetStatePresentHeadset), "present-headset") == 0);
    CHECK(nuwa_headset_state_name((unsigned)99) != NULL);

    /* Default opts = 0: blocked, no I2C probe, no GPIO7, no RX macro action, regardless of events. */
    NuwaHeadsetStateMachine sm;
    NuwaHeadsetActions a;
    nuwa_headset_init(&sm, 0);
    CHECK(sm.state == NuwaHeadsetStateBlocked && !nuwa_headset_ready(&sm));
    CHECK(sm.gpio7_level == 0 && sm.rx_macro_on == 0 && sm.hph_on == 0 && sm.headset_mic_on == 0 && sm.mbhc_on == 0);
    const NuwaHeadsetEvent events[] = {
        NuwaHeadsetEventNone, NuwaHeadsetEventInsertHeadphone, NuwaHeadsetEventInsertHeadset,
        NuwaHeadsetEventRemove, NuwaHeadsetEventFsaReady, NuwaHeadsetEventFsaError,
        NuwaHeadsetEventTimeout, NuwaHeadsetEventRxSettled, NuwaHeadsetEventRxError
    };
    for (unsigned i = 0; i < sizeof events / sizeof events[0]; ++i) {
        CHECK(nuwa_headset_step(&sm, events[i], 1000, &a) == 0 && no_actions(&a));
        CHECK(sm.state == NuwaHeadsetStateBlocked && sm.probe_attempts == 0);
    }
    nuwa_headset_init(NULL, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_step(NULL, NuwaHeadsetEventNone, 0, &a) == 0 && no_actions(&a));
    nuwa_headset_init(&sm, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, NULL) == 0);

    /* Any missing capability bit keeps the machine blocked with zero actions. */
    for (uint32_t opts = 0; opts < NUWA_HEADSET_OPT_ALL; ++opts) {
        nuwa_headset_init(&sm, opts);
        CHECK(sm.state == NuwaHeadsetStateBlocked && !nuwa_headset_ready(&sm));
        CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, &a) == 0 && no_actions(&a));
        CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadset, 500, &a) == 0 && no_actions(&a));
        CHECK(sm.state == NuwaHeadsetStateBlocked && sm.probe_attempts == 0 && sm.rx_macro_on == 0);
    }

    /* Full opt-in: FSA probe, insert debounce, GPIO7/FSA switch, settle, HPH/RX enable. */
    nuwa_headset_init(&sm, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_ready(&sm) && sm.state == NuwaHeadsetStateDetached);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, &a) == 1);
    CHECK(a.probe_fsa == 1 && a.fsa_write_count == 0 && a.gpio7_level == -1 && a.rx_macro_enable == 0 &&
          a.hph_enable == 0 && a.delay_ms == NUWA_HEADSET_FSA_PROBE_MS);
    CHECK(sm.state == NuwaHeadsetStateProbing && sm.probe_attempts == 1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaReady, 0, &a) == 0 && no_actions(&a));
    CHECK(sm.state == NuwaHeadsetStateDetached && sm.fsa_present == 1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadphone, 0, &a) == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_DEBOUNCE_INSERT_MS && a.gpio7_level == -1 && a.probe_fsa == 0);
    CHECK(sm.state == NuwaHeadsetStateDebounceInsert && sm.accessory == NuwaHeadsetAccessoryHeadphone);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 100, &a) == 0 && no_actions(&a));
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, NUWA_HEADSET_DEBOUNCE_INSERT_MS, &a) == 1);
    CHECK(a.gpio7_level == 1 && a.fsa_write_count == 2);
    CHECK(a.fsa_writes[0].reg == NUWA_HEADSET_FSA_REG_SWITCH && a.fsa_writes[0].value == NUWA_HEADSET_FSA_SWITCH_HEADPHONE);
    CHECK(a.fsa_writes[1].reg == NUWA_HEADSET_FSA_REG_ENABLE && a.fsa_writes[1].value == NUWA_HEADSET_FSA_ENABLE_ON);
    CHECK(a.rx_macro_enable == 0 && a.hph_enable == 0 && a.headset_mic_enable == 0 && a.mbhc_enable == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_FSA_SETTLE_MS && sm.state == NuwaHeadsetStateSwitching && sm.gpio7_level == 1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 5, &a) == 0 && no_actions(&a));
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_FSA_SETTLE_MS, &a) == 1);
    CHECK(a.gpio7_level == -1 && a.rx_macro_enable == 1 && a.hph_enable == 1 && a.headset_mic_enable == 0 && a.mbhc_enable == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_MBHC_POLL_MS && sm.state == NuwaHeadsetStatePresentHeadphone);
    CHECK(sm.gpio7_level == 1 && sm.rx_macro_on == 1 && sm.hph_on == 1 && sm.headset_mic_on == 0 && sm.mbhc_on == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, &a) == 0 && no_actions(&a));

    /* Present headphone -> headset type switch keeps GPIO7 active, re-programs FSA, then enables AMIC2 mic path. */
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadset, 0, &a) == 1);
    CHECK(a.gpio7_level == 1 && a.fsa_write_count == 2 && a.fsa_writes[0].value == NUWA_HEADSET_FSA_SWITCH_HEADSET &&
          a.fsa_writes[1].value == NUWA_HEADSET_FSA_ENABLE_ON);
    CHECK(a.rx_macro_enable == 0 && a.hph_enable == 0 && a.headset_mic_enable == 0 && a.mbhc_enable == 0 &&
          a.delay_ms == NUWA_HEADSET_FSA_SETTLE_MS);
    CHECK(sm.state == NuwaHeadsetStateSwitching && sm.rx_macro_on == 0 && sm.hph_on == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRxSettled, 0, &a) == 1);
    CHECK(a.rx_macro_enable == 1 && a.hph_enable == 1 && a.headset_mic_enable == 1 && a.mbhc_enable == 1);
    CHECK(a.delay_ms == NUWA_HEADSET_MBHC_POLL_MS && sm.state == NuwaHeadsetStatePresentHeadset && sm.headset_mic_on == 1 && sm.mbhc_on == 1);

    /* Remove debounce then safe teardown: disable codec/HPH/RX, FSA off, GPIO7 idle low. */
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRemove, 0, &a) == 0);
    CHECK(sm.state == NuwaHeadsetStateDebounceRemove && a.delay_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS && a.gpio7_level == -1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, NUWA_HEADSET_DEBOUNCE_REMOVE_MS - 1, &a) == 0 && no_actions(&a));
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, NUWA_HEADSET_DEBOUNCE_REMOVE_MS, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.fsa_write_count == 2);
    CHECK(a.fsa_writes[0].reg == NUWA_HEADSET_FSA_REG_ENABLE && a.fsa_writes[0].value == NUWA_HEADSET_FSA_ENABLE_OFF);
    CHECK(a.fsa_writes[1].reg == NUWA_HEADSET_FSA_REG_SWITCH && a.fsa_writes[1].value == NUWA_HEADSET_FSA_SWITCH_OFF);
    CHECK(a.rx_macro_enable == 0 && a.hph_enable == 0 && a.headset_mic_enable == 0 && a.mbhc_enable == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_RX_POWER_DOWN_MS && sm.state == NuwaHeadsetStateDetached && sm.accessory == NuwaHeadsetAccessoryNone);
    CHECK(sm.gpio7_level == 0 && sm.rx_macro_on == 0 && sm.hph_on == 0 && sm.headset_mic_on == 0 && sm.mbhc_on == 0);

    /* Probe/error handling emits no GPIO7/RX action and retries after timeout. */
    nuwa_headset_init(&sm, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, &a) == 1 && a.probe_fsa == 1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaError, 0, &a) == 0);
    CHECK(a.probe_fsa == 0 && a.fsa_write_count == 0 && a.gpio7_level == -1 && a.rx_macro_enable == 0 &&
          a.hph_enable == 0 && a.delay_ms == NUWA_HEADSET_ERROR_RETRY_MS);
    CHECK(sm.state == NuwaHeadsetStateError && sm.error_count == 1 && sm.gpio7_level == 0 && sm.rx_macro_on == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_ERROR_RETRY_MS, &a) == 1);
    CHECK(a.probe_fsa == 1 && a.gpio7_level == -1 && a.rx_macro_enable == 0 && a.delay_ms == NUWA_HEADSET_FSA_PROBE_MS);
    CHECK(sm.state == NuwaHeadsetStateProbing && sm.probe_attempts == 2);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_FSA_PROBE_MS, &a) == 0);
    CHECK(a.probe_fsa == 0 && a.fsa_write_count == 0 && a.gpio7_level == -1 && a.rx_macro_enable == 0 &&
          a.hph_enable == 0 && a.delay_ms == NUWA_HEADSET_ERROR_RETRY_MS);
    CHECK(sm.state == NuwaHeadsetStateError && sm.error_count == 2);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaReady, 0, &a) == 0 && no_actions(&a) && sm.state == NuwaHeadsetStateDetached);

    /* FSA/RX error while present performs emergency shutdown and never leaves GPIO7/RX active. */
    drive_to_present(&sm, NuwaHeadsetAccessoryHeadset);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRxError, 0, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.fsa_write_count == 2 && a.fsa_writes[0].value == NUWA_HEADSET_FSA_ENABLE_OFF &&
          a.fsa_writes[1].value == NUWA_HEADSET_FSA_SWITCH_OFF);
    CHECK(a.rx_macro_enable == 0 && a.hph_enable == 0 && a.headset_mic_enable == 0 && a.mbhc_enable == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_RX_POWER_DOWN_MS && sm.state == NuwaHeadsetStateError && sm.error_count == 1);
    CHECK(sm.gpio7_level == 0 && sm.rx_macro_on == 0 && sm.hph_on == 0 && sm.headset_mic_on == 0 && sm.mbhc_on == 0);

    drive_to_present(&sm, NuwaHeadsetAccessoryHeadphone);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaError, 0, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.fsa_write_count == 2 && a.rx_macro_enable == 0 && a.hph_enable == 0 &&
          sm.state == NuwaHeadsetStateError && sm.error_count == 1);

    /* Remove during switch settle turns FSA/GPIO7 off and preserves the 200 ms remove debounce. */
    drive_to_present(&sm, NuwaHeadsetAccessoryHeadphone);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRemove, 0, &a) == 0 && sm.state == NuwaHeadsetStateDebounceRemove);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaError, 0, &a) == 1 && a.gpio7_level == 0 && a.rx_macro_enable == 0 &&
          sm.state == NuwaHeadsetStateError);

    /* Switching -> Remove (e.g. during a headset type switch settle) tears down and returns 200 ms debounce delay. */
    drive_to_present(&sm, NuwaHeadsetAccessoryHeadphone);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadset, 0, &a) == 1 && sm.state == NuwaHeadsetStateSwitching);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRemove, 5, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.fsa_write_count == 2 && a.fsa_writes[0].value == NUWA_HEADSET_FSA_ENABLE_OFF &&
          a.fsa_writes[1].value == NUWA_HEADSET_FSA_SWITCH_OFF && a.rx_macro_enable == 0 && a.hph_enable == 0 &&
          a.headset_mic_enable == 0 && a.mbhc_enable == 0);
    CHECK(a.delay_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS && sm.state == NuwaHeadsetStateDebounceRemove &&
          sm.timer_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS && sm.gpio7_level == 0 && sm.rx_macro_on == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, NUWA_HEADSET_DEBOUNCE_REMOVE_MS - 1, &a) == 0 && no_actions(&a));
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, NUWA_HEADSET_DEBOUNCE_REMOVE_MS, &a) == 1 &&
          a.gpio7_level == 0 && a.fsa_write_count == 2 && sm.state == NuwaHeadsetStateDetached &&
          sm.accessory == NuwaHeadsetAccessoryNone);

    /* Switching -> Remove immediately after enter also returns the 200 ms debounce delay. */
    drive_to_present(&sm, NuwaHeadsetAccessoryHeadset);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadphone, 0, &a) == 1 && sm.state == NuwaHeadsetStateSwitching);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRemove, 0, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.delay_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS &&
          sm.state == NuwaHeadsetStateDebounceRemove && sm.timer_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS);

    /* Debounce cancellation: insert then remove before timeout produces cleanup only after remove debounce. */
    nuwa_headset_init(&sm, NUWA_HEADSET_OPT_ALL);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventNone, 0, &a) == 1 && a.probe_fsa == 1);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventFsaReady, 0, &a) == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventInsertHeadphone, 0, &a) == 0);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventRemove, 50, &a) == 0);
    CHECK(sm.state == NuwaHeadsetStateDebounceRemove && a.delay_ms == NUWA_HEADSET_DEBOUNCE_REMOVE_MS);
    CHECK(nuwa_headset_step(&sm, NuwaHeadsetEventTimeout, NUWA_HEADSET_DEBOUNCE_REMOVE_MS, &a) == 1);
    CHECK(a.gpio7_level == 0 && a.fsa_write_count == 2 && a.rx_macro_enable == 0 && sm.state == NuwaHeadsetStateDetached);

    puts("PASS nuwa headset core: default blocked/no-IO, FSA/GPIO7/MBHC/HPH state machine, cleanup and timing contract");
    printf("nuwa_headset_host checks=%u\n", checks);
    return 0;
}
