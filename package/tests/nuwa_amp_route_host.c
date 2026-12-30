/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaAmpRoute.h"
#include "NuwaCs35l41.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

static unsigned find_value(const Cs35Step *steps, unsigned count, uint32_t reg, uint32_t *value)
{
    unsigned found = 0;
    for (unsigned i = 0; i < count; ++i) {
        if (steps[i].reg == reg && (steps[i].op == Cs35Update || steps[i].op == Cs35Write)) {
            if (value) *value = steps[i].value;
            found = i + 1;
        }
    }
    return found;
}

int main(void)
{
    NuwaAmpRoutePlan stereo, handset;
    CHECK(!nuwa_amp_route_plan(0, NULL));
    CHECK(NUWA_AMP_ROUTE_DEFAULT == NUWA_AMP_ROUTE_STEREO);
    CHECK(nuwa_amp_route_plan(0, &stereo));
    CHECK(stereo.route == NUWA_AMP_ROUTE_STEREO && stereo.active_mask == 3u && stereo.power_up_mask == 3u &&
          stereo.power_down_mask == 3u);
    CHECK(stereo.slot[0] == 1u && stereo.slot[1] == 0u);
    CHECK(stereo.gain_db[0] == 18u && stereo.gain_db[1] == 18u && stereo.gain_cap_db[0] == 18u && stereo.gain_cap_db[1] == 18u);
    CHECK(stereo.fast_switch_file == NULL && stereo.requires_dsp_firmware == 0u && stereo.handset_active == 0u);
    CHECK(NUWA_AMP_I2C_ADDR_BOTTOM == 0x40u && NUWA_AMP_I2C_ADDR_TOP == 0x42u);
    CHECK(NUWA_AMP_RESET_GPIO_BOTTOM == 183u && NUWA_AMP_RESET_GPIO_TOP == 182u);

    CHECK(nuwa_amp_route_plan(1, &handset));
    CHECK(handset.route == NUWA_AMP_ROUTE_TOP_HANDSET && handset.active_mask == 2u && handset.power_up_mask == 2u &&
          handset.power_down_mask == 1u);
    CHECK(handset.slot[0] == 1u && handset.slot[1] == 0u);
    CHECK(handset.gain_db[0] == 0u && handset.gain_db[1] == NUWA_AMP_GAIN_HANDSET_DB && handset.gain_cap_db[1] == 12u);
    CHECK(handset.fast_switch_file && strcmp(handset.fast_switch_file, "T-handset.txt") == 0);
    CHECK(handset.requires_dsp_firmware == 1u && handset.handset_active == 0u && NUWA_AMP_HANDSET_PCM_GAIN == 5u);
    NuwaAmpRoutePlan fallback;
    CHECK(nuwa_amp_route_plan(99, &fallback) && fallback.route == NUWA_AMP_ROUTE_STEREO && fallback.fast_switch_file == NULL);

    unsigned order[NUWA_AMP_ROUTE_COUNT] = {9, 9};
    CHECK(nuwa_amp_route_power_order(&stereo, 0, order) == 2 && order[0] == 0 && order[1] == 1);
    order[0] = order[1] = 9;
    CHECK(nuwa_amp_route_power_order(&stereo, 1, order) == 2 && order[0] == 0 && order[1] == 1);
    order[0] = order[1] = 9;
    CHECK(nuwa_amp_route_power_order(&handset, 0, order) == 1 && order[0] == 1);
    order[0] = order[1] = 9;
    CHECK(nuwa_amp_route_power_order(&handset, 1, order) == 1 && order[0] == 0);
    CHECK(nuwa_amp_route_power_order(NULL, 0, order) == 0 && nuwa_amp_route_power_order(&stereo, 0, NULL) == 0);

    CHECK(nuwa_amp_route_can_activate(&stereo, 0, 0) == 1 && stereo.handset_active == 0u);
    CHECK(nuwa_amp_route_can_activate(&handset, 0, 0) == 0);
    CHECK(nuwa_amp_route_can_activate(&handset, 1, 0) == 0);
    CHECK(nuwa_amp_route_can_activate(&handset, 0, 1) == 0);
    CHECK(nuwa_amp_route_can_activate(&handset, 1, 1) == 1);
    CHECK(nuwa_amp_route_can_activate(NULL, 1, 1) == 0);
    CHECK(nuwa_amp_route_activate(&stereo, 0, 0) == 1 && stereo.handset_active == 0u);
    CHECK(nuwa_amp_route_activate(&handset, 0, 1) == 0 && handset.handset_active == 0u);
    CHECK(nuwa_amp_route_activate(&handset, 1, 0) == 0 && handset.handset_active == 0u);
    CHECK(nuwa_amp_route_activate(&handset, 1, 1) == 1 && handset.handset_active == 1u);
    NuwaAmpRoutePlan stereo2;
    CHECK(nuwa_amp_route_plan(0, &stereo2) && nuwa_amp_route_activate(&stereo2, 0, 0) == 1 && stereo2.handset_active == 0u);

    CHECK(nuwa_amp_route_clamp_gain(&stereo, 0, 20) == 18u && nuwa_amp_route_clamp_gain(&stereo, 1, 12) == 12u);
    CHECK(nuwa_amp_route_clamp_gain(&handset, 1, 20) == 12u && nuwa_amp_route_clamp_gain(&handset, 0, 12) == 0u);
    CHECK(nuwa_amp_route_clamp_gain(&stereo, 2, 12) == 0u && nuwa_amp_route_clamp_gain(NULL, 0, 12) == 0u);

    Cs35Step steps[CS35_MAX_STEPS], direct[CS35_MAX_STEPS];
    CHECK(nuwa_amp_route_power_program(&stereo, 0, 1, steps) == cs35_power_down_program(direct));
    CHECK(steps[0].op == Cs35Update && steps[0].reg == CS35_BLOCK_ENABLES && steps[0].mask == 1u && steps[0].value == 0u);
    CHECK(nuwa_amp_route_power_program(&stereo, 1, 0, steps) == cs35_power_up_program(direct));
    CHECK(steps[0].op == Cs35Update && steps[0].reg == CS35_ASP_ENABLES1 && steps[0].value == (1u << 16));
    CHECK(nuwa_amp_route_power_program(&handset, 1, 0, steps) > 0);
    CHECK(nuwa_amp_route_power_program(&handset, 0, 1, steps) > 0);
    CHECK(nuwa_amp_route_power_program(&handset, 0, 0, steps) == 0);
    CHECK(nuwa_amp_route_power_program(&handset, 1, 1, steps) == 0);
    CHECK(nuwa_amp_route_power_program(&stereo, 2, 0, steps) == 0);
    CHECK(nuwa_amp_route_power_program(&stereo, 0, 0, NULL) == 0);

    unsigned n = nuwa_amp_route_gain_program(&stereo, 0, 20, steps);
    CHECK(n == 1 && steps[0].op == Cs35Update && steps[0].reg == CS35_AMP_GAIN && steps[0].mask == 0x3e0u && steps[0].value == (18u << 5));
    n = nuwa_amp_route_gain_program(&handset, 1, 20, steps);
    CHECK(n == 1 && steps[0].reg == CS35_AMP_GAIN && steps[0].mask == 0x3e0u && steps[0].value == (12u << 5));
    CHECK(nuwa_amp_route_gain_program(&handset, 0, 12, steps) == 0);
    CHECK(nuwa_amp_route_gain_program(&stereo, 0, 12, NULL) == 0);
    CHECK(cs35_gain_program(steps, 21) == 0 && cs35_gain_program(steps, 18) == 1 && steps[0].value == (18u << 5));

    /* Production stereo init program still selects bottom slot 1 / top slot 0 at 18 dB. */
    for (unsigned amp = 0; amp < NUWA_AMP_ROUTE_COUNT; ++amp) {
        n = cs35_init_program(steps, stereo.slot[amp]);
        CHECK(n > 0 && n <= CS35_MAX_STEPS);
        uint32_t slot = 0xffffffffu, gain = 0xffffffffu;
        CHECK(find_value(steps, n, 0x4820u, &slot) && slot == stereo.slot[amp]);
        CHECK(find_value(steps, n, 0x6c04u, &gain) && gain == (18u << 5));
        CHECK(stereo.gain_db[amp] == 18u);
    }

    NuwaAmpFaultState fault;
    nuwa_amp_route_fault_init(&stereo, 0, &fault);
    CHECK(fault.gainDb == 18u && fault.maxGainDb == 18u && fault.minGainDb == 8u && fault.cleanPolls == 0);
    nuwa_amp_route_fault_init(&handset, 1, &fault);
    CHECK(fault.gainDb == 12u && fault.maxGainDb == 12u && fault.minGainDb == 8u);
    CHECK(nuwa_amp_fault_update(&fault, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStepDown && fault.gainDb == 10u);
    CHECK(nuwa_amp_fault_update(&fault, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStepDown && fault.gainDb == 8u);
    CHECK(nuwa_amp_fault_update(&fault, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStop && fault.gainDb == 8u);
    NuwaAmpFaultState recover;
    nuwa_amp_route_fault_init(&handset, 1, &recover);
    CHECK(nuwa_amp_fault_update(&recover, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStepDown && recover.gainDb == 10u);
    for (unsigned i = 0; i < NUWA_CS35L41_RECOVER_CLEAN_POLLS - 1; ++i)
        CHECK(nuwa_amp_fault_update(&recover, 0) == NuwaAmpFaultNone && recover.gainDb == 10u);
    CHECK(nuwa_amp_fault_update(&recover, 0) == NuwaAmpFaultRecover && recover.gainDb == 12u && recover.steps == 0);
    nuwa_amp_route_fault_init(NULL, 0, &fault);
    CHECK(fault.gainDb == 18u && fault.maxGainDb == 18u);
    nuwa_amp_route_fault_init(&stereo, 2, &fault);
    CHECK(fault.gainDb == 18u && fault.maxGainDb == 18u);
    nuwa_amp_route_fault_init(&handset, 1, NULL);

    puts("PASS nuwa amp route: stereo default, top-only handset scaffold, power order, gain cap, fault state");
    printf("nuwa_amp_route_host checks=%u\n", checks);
    return 0;
}
