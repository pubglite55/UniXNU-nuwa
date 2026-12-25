// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests of sheng's platform sleep wake sources (package/ShengSleep.h): the TLMM interrupt enables kept while asleep, the lid's
// detection, the power key's check and the wake press the buttons thread does not report.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ShengSleep.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

// The lid pin as KeyboardProbe sets it: target AP (3 << 5), raw status (bit 4), both edges (3 << 2), polarity (bit 1), enabled.
#define LID_CFG 0x7fu

static void fill(uint32_t cfg[SHENG_SLEEP_GPIO_COUNT])
{
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) cfg[i] = 0x60u | ((i % 4u) << 2) | ((i & 1u) << 1) | 1u;
    cfg[SHENG_SLEEP_LID_GPIO] = LID_CFG;
}

static void tlmm_keep_only_lid(void)
{
    uint32_t cfg[SHENG_SLEEP_GPIO_COUNT], out[SHENG_SLEEP_GPIO_COUNT];
    fill(cfg);
    sheng_sleep_tlmm_keep(cfg, out);
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (i == SHENG_SLEEP_LID_GPIO) {
            CHECK(out[i] == cfg[i]);
        } else {
            CHECK((out[i] & SHENG_SLEEP_INTR_ENABLE) == 0);
            CHECK((out[i] | SHENG_SLEEP_INTR_ENABLE) == cfg[i]);   // polarity, detection, target unchanged
        }
    }
}

// A pin routed to another processor (INTR_CFG target bits 7:5 not 3, the application processor) is that processor's: left as it is.
static void tlmm_keep_leaves_other_targets(void)
{
    uint32_t cfg[SHENG_SLEEP_GPIO_COUNT], out[SHENG_SLEEP_GPIO_COUNT];
    fill(cfg);
    cfg[10] = (0u << 5) | (1u << 2) | 1u;               // target 0
    cfg[11] = (4u << 5) | (3u << 2) | 1u;               // target 4
    sheng_sleep_tlmm_keep(cfg, out);
    CHECK(out[10] == cfg[10] && out[11] == cfg[11]);
    CHECK((out[12] & SHENG_SLEEP_INTR_ENABLE) == 0);    // an application processor pin next to them is still turned off
}

static void tlmm_two_rounds(void)
{
    uint32_t cfg[SHENG_SLEEP_GPIO_COUNT], copy[SHENG_SLEEP_GPIO_COUNT], a[SHENG_SLEEP_GPIO_COUNT], b[SHENG_SLEEP_GPIO_COUNT];
    fill(cfg);
    memcpy(copy, cfg, sizeof cfg);
    sheng_sleep_tlmm_keep(cfg, a);
    sheng_sleep_tlmm_keep(cfg, b);
    CHECK(memcmp(a, b, sizeof a) == 0);
    CHECK(memcmp(cfg, copy, sizeof cfg) == 0);
}

static void reserved_pins_not_usable(void)
{
    /* nuwa stock DTB pinctrl@f100000 gpio-reserved-ranges = <32 8>: secure pins 32..39, a superset of sheng's <36 4>. */
    CHECK(SHENG_SLEEP_RESERVED_FIRST == 32u && SHENG_SLEEP_RESERVED_COUNT == 8u);
    CHECK(sheng_sleep_pin_usable(SHENG_SLEEP_RESERVED_FIRST - 1));
    for (uint32_t i = SHENG_SLEEP_RESERVED_FIRST; i < SHENG_SLEEP_RESERVED_FIRST + SHENG_SLEEP_RESERVED_COUNT; ++i)
        CHECK(!sheng_sleep_pin_usable(i));
    CHECK(sheng_sleep_pin_usable(SHENG_SLEEP_RESERVED_FIRST + SHENG_SLEEP_RESERVED_COUNT));
    CHECK(sheng_sleep_pin_usable(SHENG_SLEEP_LID_GPIO));
    CHECK(sheng_sleep_pin_usable(SHENG_SLEEP_GPIO_COUNT - 1));
    CHECK(!sheng_sleep_pin_usable(SHENG_SLEEP_GPIO_COUNT));
}

static void lid_open_wakes(void) {CHECK(sheng_sleep_lid_wakes(1u) == 1); CHECK(sheng_sleep_lid_wakes(3u) == 1);}
static void lid_closed_sleeps(void) {CHECK(sheng_sleep_lid_wakes(0u) == 0); CHECK(sheng_sleep_lid_wakes(2u) == 0);}

// Closed when the sleep began: level high while asleep, so a lid already open when the wait starts holds the interrupt pending.
static void lid_level_high_when_closed_at_sleep(void)
{
    CHECK(sheng_sleep_lid_cfg(LID_CFG, 1) == 0x73u);   // detection 0 (level), polarity high, enabled; target and raw status kept
    CHECK(sheng_sleep_lid_cfg(0x6du, 1) == 0x63u);
    CHECK(sheng_sleep_lid_cfg(0x6cu, 1) == 0x63u);     // enabled even if it was not
}

// Open when the sleep began (the menu's Sleep): the lid keeps its edges; closing it does not wake, opening it again does.
static void lid_unchanged_when_open_at_sleep(void)
{
    CHECK(sheng_sleep_lid_cfg(LID_CFG, 0) == LID_CFG);
}

static void lid_open_before_wait_wakes_at_once(void)
{
    const uint32_t cfg = sheng_sleep_lid_cfg(LID_CFG, 1);
    CHECK((cfg & (3u << 2)) == 0 && (cfg & (1u << 1)) && (cfg & SHENG_SLEEP_INTR_ENABLE));   // pending while the line is high
    CHECK(sheng_sleep_lid_wakes(1u) == 1);
}

static void power_pressed_wakes(void) {CHECK(sheng_sleep_power_wakes(0x80u, 0) == 1); CHECK(sheng_sleep_power_wakes(0xc0u, 0x40u) == 1);}
static void power_latched_counts_as_pressed(void) {CHECK(sheng_sleep_power_wakes(0, 0x80u) == 1);}
static void power_idle_sleeps(void)
{
    CHECK(sheng_sleep_power_wakes(0, 0) == 0);
    CHECK(sheng_sleep_power_wakes(0x40u, 0x40u) == 0);   // volume down (RESIN) only
    CHECK(sheng_sleep_power_wakes(0x01u, 0x01u) == 0);
}

static void wake_press_and_release_swallowed(void)
{
    int pending = 1;
    CHECK(sheng_sleep_swallow(&pending, 1) == 0);
    CHECK(pending == 1);
    CHECK(sheng_sleep_swallow(&pending, 1) == 0);   // still held
    CHECK(sheng_sleep_swallow(&pending, 0) == 0);   // its release
    CHECK(pending == 0);
}

static void next_press_reported(void)
{
    int pending = 1;
    (void)sheng_sleep_swallow(&pending, 1);
    (void)sheng_sleep_swallow(&pending, 0);
    CHECK(sheng_sleep_swallow(&pending, 1) == 1);
    CHECK(sheng_sleep_swallow(&pending, 0) == 0);
    CHECK(pending == 0);
}

// The press and release were both over before the thread looked: the first look ends the swallowing.
static void released_before_first_look(void)
{
    int pending = 1;
    CHECK(sheng_sleep_swallow(&pending, 0) == 0);
    CHECK(pending == 0);
    CHECK(sheng_sleep_swallow(&pending, 1) == 1);
}

static void woke_by_names(void)
{
    CHECK(strcmp(sheng_sleep_woke_by(SHENG_SLEEP_ARMCPU_TIMER, ShengWakeNone), "timer") == 0);
    CHECK(strcmp(sheng_sleep_woke_by(SHENG_SLEEP_ARMCPU_SOURCE, ShengWakeLid), "lid") == 0);
    CHECK(strcmp(sheng_sleep_woke_by(SHENG_SLEEP_ARMCPU_SOURCE, ShengWakePower), "power") == 0);
    CHECK(strcmp(sheng_sleep_woke_by(SHENG_SLEEP_ARMCPU_TIMER, ShengWakePower), "power") == 0);   // a source the board accepted wins
    CHECK(strcmp(sheng_sleep_woke_by(0, ShengWakeNone), "nothing") == 0);
    CHECK(strcmp(sheng_sleep_woke_by(3u, ShengWakeNone), "storm") == 0);   // ArmcpuWakeStorm: a line kept firing
}

// The lid pin's status is cleared before every wait, the lid open too: an edge latched while the system was awake (the lid opened or
// closed some time before; KeyboardProbe polls the pin and leaves the status) raised the summary the moment the wait began, and with
// the lid open that is a wake: the system woke 3 ms after it slept (seen on the tablet: sleeps 1, woke by lid).
static void lid_status_cleared_open_or_closed(void)
{
    CHECK(sheng_sleep_clear_lid_status(1));
    CHECK(sheng_sleep_clear_lid_status(0));
}

// Phone (nuwa, no lid sensor): mask every AP-targeted GPIO interrupt including GPIO 171 while keeping other processors' pins intact.
static void tlmm_mask_all_for_phone_no_lid(void)
{
    uint32_t cfg[SHENG_SLEEP_GPIO_COUNT], out[SHENG_SLEEP_GPIO_COUNT];
    fill(cfg);
    cfg[10] = (0u << 5) | (1u << 2) | 1u;
    cfg[11] = (4u << 5) | (3u << 2) | 1u;
    sheng_sleep_tlmm_mask_all(cfg, out);
    for (uint32_t i = 0; i < SHENG_SLEEP_GPIO_COUNT; ++i) {
        if (i == 10 || i == 11) {
            CHECK(out[i] == cfg[i]);
        } else {
            CHECK((out[i] & SHENG_SLEEP_INTR_ENABLE) == 0);
            CHECK((out[i] | SHENG_SLEEP_INTR_ENABLE) == cfg[i]);
        }
    }
    CHECK((out[SHENG_SLEEP_LID_GPIO] & SHENG_SLEEP_INTR_ENABLE) == 0);
}

// Mirror of BluetoothProbe.cpp's UART14 in-band sleep state machine (bt-sleep=1 opt-in gate, quiesce/resume, IBS fallback).
struct bt_sleep_sim {
    uint32_t sleep_enabled, started, sleep_requested, sleep_seq, sleep_acked;
    int powered, gated, clocked, geni_state;
    int sleep_quiesced, sleep_gated_by_us;
    int clock_vote_rc;
    unsigned vote_off_calls, vote_on_calls, fallback_quiesces, irq_masks, irq_unmasks, geni_resumes;
};

static void sim_bt_quiesce_worker(struct bt_sleep_sim *bt)
{
    if (!bt->sleep_quiesced) {
        if (bt->powered) {
            if (!bt->gated) {
                bt->vote_off_calls++;
                if (bt->clock_vote_rc == 0) {
                    bt->gated = 1;
                    bt->clocked = 0;
                    bt->sleep_gated_by_us = 1;
                } else {
                    if (bt->geni_state == 2) { bt->fallback_quiesces++; bt->geni_state = 1; }
                    bt->irq_masks++;
                    if (bt->clocked) { bt->clocked = 0; bt->gated = 1; }
                    bt->sleep_gated_by_us = 1;
                }
            } else {
                bt->sleep_gated_by_us = 0;
            }
        }
        bt->sleep_quiesced = 1;
    }
    bt->sleep_acked = bt->sleep_seq;
}

static void sim_bt_resume_worker(struct bt_sleep_sim *bt)
{
    if (!bt->sleep_quiesced) return;
    bt->sleep_quiesced = 0;
    if (!bt->powered) { bt->sleep_gated_by_us = 0; return; }
    if (bt->sleep_gated_by_us) {
        bt->sleep_gated_by_us = 0;
        if (bt->gated) { bt->vote_on_calls++; bt->gated = 0; bt->clocked = 1; bt->geni_state = 2; }
        else if (bt->geni_state == 1) { bt->geni_resumes++; bt->geni_state = 2; }
        bt->irq_unmasks++;
    }
}

static uint32_t sim_bt_request_quiesce(struct bt_sleep_sim *bt)
{
    if (!bt->sleep_enabled || !bt->started) return 0;
    const uint32_t already = bt->sleep_requested;
    bt->sleep_requested = 1u;
    const uint32_t seq = already ? bt->sleep_seq : ++bt->sleep_seq;
    sim_bt_quiesce_worker(bt);
    return seq;
}

static void sim_bt_request_resume(struct bt_sleep_sim *bt)
{
    if (!bt->sleep_enabled) return;
    bt->sleep_requested = 0u;
    if (bt->started) sim_bt_resume_worker(bt);
}

static void bt_uart14_sleep_opt_in_and_state_machine(void)
{
    // Default OFF (bt-sleep unset): quiesce/resume are complete no-ops.
    struct bt_sleep_sim bt;
    memset(&bt, 0, sizeof bt);
    bt.started = 1; bt.powered = 1; bt.clocked = 1; bt.geni_state = 2;
    CHECK(sim_bt_request_quiesce(&bt) == 0);
    CHECK(bt.sleep_requested == 0 && bt.sleep_quiesced == 0 && bt.gated == 0 && bt.vote_off_calls == 0);
    sim_bt_request_resume(&bt);
    CHECK(bt.vote_on_calls == 0 && bt.irq_unmasks == 0);

    // Opt-in enabled (bt-sleep=1), normal IBS clockVote success + idempotent second quiesce + clean resume.
    bt.sleep_enabled = 1;
    const uint32_t s1 = sim_bt_request_quiesce(&bt);
    CHECK(s1 == 1u && bt.sleep_acked == 1u && bt.sleep_quiesced == 1 && bt.sleep_gated_by_us == 1 && bt.gated == 1 && bt.vote_off_calls == 1);
    const uint32_t s1_dup = sim_bt_request_quiesce(&bt);
    CHECK(s1_dup == 1u && bt.vote_off_calls == 1);
    sim_bt_request_resume(&bt);
    CHECK(bt.sleep_requested == 0 && bt.sleep_quiesced == 0 && bt.sleep_gated_by_us == 0 && bt.gated == 0 && bt.vote_on_calls == 1 && bt.irq_unmasks == 1);

    // Fallback path when IBS clockVote races (-EBUSY): forces UART14 quiesce, masks IRQ, gates clock, resumes cleanly.
    bt.clock_vote_rc = -16;
    const uint32_t s2 = sim_bt_request_quiesce(&bt);
    CHECK(s2 == 2u && bt.sleep_acked == 2u && bt.fallback_quiesces == 1 && bt.irq_masks == 1 && bt.gated == 1 && bt.sleep_gated_by_us == 1);
    sim_bt_request_resume(&bt);
    CHECK(bt.sleep_quiesced == 0 && bt.gated == 0 && bt.vote_on_calls == 2 && bt.irq_unmasks == 2);

    // Already gated by IBS before sleep: sleep_gated_by_us stays 0 so resume does not force UART14 awake.
    bt.gated = 1; bt.clocked = 0; bt.clock_vote_rc = 0;
    const uint32_t s3 = sim_bt_request_quiesce(&bt);
    CHECK(s3 == 3u && bt.sleep_acked == 3u && bt.sleep_gated_by_us == 0);
    sim_bt_request_resume(&bt);
    CHECK(bt.sleep_quiesced == 0 && bt.gated == 1 && bt.vote_on_calls == 2);
}

int main(void)
{
    tlmm_keep_only_lid();
    tlmm_two_rounds();
    tlmm_keep_leaves_other_targets();
    reserved_pins_not_usable();
    lid_open_wakes();
    lid_closed_sleeps();
    lid_level_high_when_closed_at_sleep();
    lid_unchanged_when_open_at_sleep();
    lid_open_before_wait_wakes_at_once();
    power_pressed_wakes();
    power_latched_counts_as_pressed();
    power_idle_sleeps();
    wake_press_and_release_swallowed();
    next_press_reported();
    released_before_first_look();
    woke_by_names();
    lid_status_cleared_open_or_closed();
    tlmm_mask_all_for_phone_no_lid();
    bt_uart14_sleep_opt_in_and_state_machine();
    printf("%u checks\n", checks);
    return 0;
}
