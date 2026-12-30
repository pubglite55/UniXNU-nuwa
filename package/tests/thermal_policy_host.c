/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan/UBSan test for ThermalPolicy.h (CPU E-first thermal shedding, ACK high-temp curves,
 * DDR mem-thermal hysteresis, GPU DCVS activeFloor/thermal-ceiling precedence, and idle framing/mem tier). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "../ThermalPolicy.h"

static void test_cpu_thermal_caps(void)
{
    assert(sheng_thermal_domain_cap_pct(0, 65000, 77999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 77999, 77999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 79999, 79999, 0, 0, 1, 0) == 100u);

    assert(sheng_thermal_domain_cap_pct(0, 65000, 77999, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 77999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 71999, 77999, 0, 1, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(0, 72000, 70000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 78000, 0, 0, 1, 0) == 89u);
    assert(sheng_thermal_domain_cap_pct(0, 76000, 70000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 82000, 0, 0, 1, 0) == 83u);
    assert(sheng_thermal_domain_cap_pct(0, 80000, 70000, 0, 0, 1, 0) == 73u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 86000, 0, 0, 1, 0) == 73u);

    uint32_t prev1 = 100u, prev2 = 100u;
    for (int32_t mc = 60000; mc <= 115000; mc += 500) {
        const uint32_t p1 = sheng_thermal_domain_cap_pct(1, mc, mc, 0, 0, 1, 0);
        const uint32_t p2 = sheng_thermal_domain_cap_pct(2, mc, mc, 0, 0, 1, 0);
        assert(p1 <= prev1 && p1 >= 60u);
        assert(p2 <= prev2 && p2 >= 60u);
        prev1 = p1;
        prev2 = p2;
    }
    assert(sheng_thermal_domain_cap_pct(1, 78000, 78000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(1, 88000, 88000, 0, 0, 1, 0) == 60u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 0, 0, 1, 0) == 100u);
    assert(sheng_thermal_domain_cap_pct(2, 90000, 90000, 0, 0, 1, 0) == 60u);

    int mem_active = 0;
    sheng_thermal_mem_update(&mem_active, 79999);
    assert(mem_active == 0);
    sheng_thermal_mem_update(&mem_active, 80000);
    assert(mem_active == 1);
    sheng_thermal_mem_update(&mem_active, 75000);
    assert(mem_active == 1);
    assert(sheng_thermal_domain_cap_pct(1, 70000, 70000, 0, 0, 1, mem_active) == 80u);
    assert(sheng_thermal_domain_cap_pct(2, 70000, 70000, 0, 0, 1, mem_active) == 80u);
    assert(sheng_thermal_domain_cap_pct(0, 65000, 70000, 0, 0, 1, mem_active) == 66u);
    sheng_thermal_mem_update(&mem_active, 74999);
    assert(mem_active == 0);

    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 108000, 108000, 3, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 110000, 110000, 4, 1, 1, 1) == 768000u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 3, 0, 1, 0) == 65u);
    assert(sheng_thermal_domain_cap_pct(1, 80000, 80000, 4, 0, 1, 0) == 50u);
    assert(sheng_thermal_domain_cap_pct(2, 80000, 80000, 4, 0, 1, 0) == 50u);

    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 75000, 0, 1, 1, 0) == 2016000u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 78000, 0, 0, 1, 0) == 1794240u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 82000, 0, 0, 1, 0) == 1673280u);
    assert(sheng_thermal_domain_cap_khz(0, 2016000, 768000, 65000, 86000, 0, 0, 1, 0) == 1471680u);
}

static void test_gpu_thermal_and_dcvs(void)
{
    static const uint32_t kGpuMHz[9] = {0, 220, 295, 348, 401, 475, 550, 615, 680};
    struct sheng_gpu_thermal_state st = {0};

    assert(sheng_gpu_thermal_cap_level(&st, 71999, 0, 8, 1) == 8u && st.tier == 0u);
    assert(sheng_gpu_thermal_cap_level(&st, 72000, 0, 8, 1) == 7u && st.tier == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 70500, 0, 8, 1) == 7u && st.tier == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 76000, 0, 8, 1) == 6u && st.tier == 2u);
    assert(sheng_gpu_thermal_cap_level(&st, 80000, 0, 8, 1) == 4u && st.tier == 3u);
    assert(sheng_gpu_thermal_cap_level(&st, 78500, 0, 8, 1) == 4u && st.tier == 3u);
    assert(sheng_gpu_thermal_cap_level(&st, 77900, 0, 8, 1) == 6u && st.tier == 2u);
    assert(sheng_gpu_thermal_cap_level(&st, 69900, 0, 8, 1) == 8u && st.tier == 0u);

    assert(sheng_gpu_thermal_cap_level(&st, 70000, 3, 8, 1) == 4u);
    assert(sheng_gpu_thermal_cap_level(&st, 70000, 4, 8, 1) == 1u);
    assert(sheng_gpu_thermal_cap_level(&st, 70000, 4, 8, 0) == 1u);

    unsigned cur = 8u, down = 0u;
    for (unsigned step = 0; step < 4u; ++step) {
        struct sheng_gpu_dcvs_decision d = sheng_gpu_dcvs_decide(
            kGpuMHz, 8, cur, 3, 4, 8, down, 0, 4800000ull, 16000000ull, 0, 408, 408, 0, 1, 1, 0, 0, 0);
        cur = d.want;
        down = d.down;
    }
    assert(cur == 7u);

    struct sheng_gpu_dcvs_decision d_floor = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 3, 3, 4, 8, 0, 0, 640000ull, 16000000ull, 0, 30, 30, 0, 1, 1, 0, 0, 0);
    assert(d_floor.want == 4u);

    struct sheng_gpu_dcvs_decision d_mod = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 4, 3, 4, 8, 0, 0, 12500000ull, 16000000ull, 0, 480, 480, 0, 1, 1, 0, 0, 0);
    assert(d_mod.want < 8u);

    struct sheng_gpu_dcvs_decision d_sat = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 4, 3, 4, 8, 0, 0, 14000000ull, 16000000ull, 0, 625, 625, 0, 1, 1, 0, 0, 0);
    assert(d_sat.want == 8u && d_sat.reason == 1u);

    struct sheng_gpu_dcvs_decision d_cap = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 8, 8, 8, 4, 0, 0, 14000000ull, 16000000ull, 40000000ull, 680, 680, 0, 1, 1, 1, 1, 1);
    assert(d_cap.want == 4u);
    struct sheng_gpu_dcvs_decision d_sleep = sheng_gpu_dcvs_decide(
        kGpuMHz, 8, 8, 8, 8, 1, 0, 0, 14000000ull, 16000000ull, 40000000ull, 680, 680, 0, 1, 1, 1, 1, 1);
    assert(d_sleep.want == 1u);
}

static void test_snapshot_freshness(void)
{
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5000000000ull, 7000000001ull, 2000000000ull) == 0);
    assert(sheng_thermal_snapshot_fresh(1, 5050000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000000ull, 5000000000ull, 2000000000ull) == 1);
    assert(sheng_thermal_snapshot_fresh(1, 5100000001ull, 5000000000ull, 2000000000ull) == 0);
    assert(sheng_thermal_snapshot_fresh(0, 5000000000ull, 5000000000ull, 2000000000ull) == 0);
    assert(sheng_thermal_snapshot_fresh(1, 0ull, 5000000000ull, 2000000000ull) == 0);
}

static void test_d0_framing_cap(void)
{
    const uint32_t d0_max = 2016000u, e_floor = 768000u;
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 0, 1, 950u, 1, 1, 1, 1u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 1, 1, 1, 0u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 499u, 1, 1, 1, 1u) == d0_max);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 0, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 0, 950u, 0, 0, 0, 1u) == 1344000u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 0, 0, 1u) == 1017600u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 0, 0, 1, 1u) == 1017600u);
    assert(sheng_d0_framing_cap_khz(d0_max, e_floor, 1, 1, 950u, 1, 1, 1, 1u) == 902400u);
    assert(sheng_d0_framing_cap_khz(d0_max, 960000u, 1, 1, 950u, 1, 1, 1, 1u) == 960000u);
}

static void test_d1_lmh_cap(void)
{
    const uint32_t d1_max = 2803200u;
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 0, 1, 950u, 1, 4u, 95000, 1u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 1, 4u, 95000, 0u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 499u, 1, 4u, 95000, 1u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 0, 950u, 0, 1u, 80000, 1u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 3u, 88000, 1u) == 2054400u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 1, 2u, 88000, 2u) == 2054400u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 84000, 0u) == d1_max);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 80000, 1u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 85000, 1u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 950u, 0, 1u, 90000, 0u) == 2457600u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 80000, 0u) == 2323200u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 550u, 0, 2u, 85000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 600u, 0, 3u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 2323200u, 1, 1, 500u, 1, 1u, 75000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 1785600u, 1, 1, 950u, 1, 4u, 95000, 0u) == 2188800u);
    assert(sheng_d1_lmh_cap_khz(d1_max, 0u, 1, 1, 950u, 0, 2u, 82000, 0u) == 2323200u);
}

static void test_gold_shed_policy(void)
{
    struct sheng_gold_shed_state st = {0, 0, 0, 0, 0};

    assert(sheng_gold_shed_update(&st, 0u, 1, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);
    assert(sheng_gold_shed_update(&st, 1u, 0, 1, 950u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 499u, 1, 1, 4u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 0, 0, 2u, 0u, 16000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u);

    assert(sheng_gold_shed_update(&st, 1u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 120; ++i) {
        assert(sheng_gold_shed_update(&st, 1u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u && st.stage2_clip_armed == 0u && st.stage2_clip_ns == 0ull);
    }

    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 400000000ull);
    assert(sheng_gold_shed_update(&st, 1u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull);

    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 900u, 0, 0, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);
    for (int i = 0; i < 200; ++i) {
        assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 3u, 0u, 8000000ull) == SHENG_CPU_MASK_SHED_A710_1);
        assert(st.active == 1u);
    }

    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 900000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_clip_armed == 1u && st.stage2_clip_ns == 0ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 799000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u && st.stage2_hold_ns == 1500000000ull);

    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 0, 2u, 0u, 500000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.stage2_hold_ns == 1500000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1499999999ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 0, 0, 2u, 0u, 1ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.hold_ns == 1000000000ull);

    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 200000000ull && st.stage2_hold_ns == 700000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 450u, 0, 0, 2u, 0u, 200000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 1000000000ull && st.stage2_hold_ns == 500000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 499000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 390u, 0, 0, 2u, 0u, 1000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.active == 1u && st.stage2_hold_ns == 0ull && st.hold_ns == 500000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 800000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_hold_ns == 1500000000ull && st.hold_ns == 1000000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 600000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.hold_ns == 400000000ull && st.stage2_hold_ns == 900000000ull);
    assert(sheng_gold_shed_update(&st, 3u, 1, 0, 100u, 0, 0, 0u, 0u, 400000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.hold_ns == 0ull && st.stage2_hold_ns == 0ull);

    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 750u, 1, 0, 1u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u);
    assert(sheng_gold_shed_update(&st, 2u, 1, 1, 950u, 1, 1, 4u, 3u, 8000000ull) == SHENG_CPU_MASK_ALL);
    assert(st.active == 0u && st.stage2_clip_armed == 0u && st.hold_ns == 0ull && st.stage2_clip_ns == 0ull && st.stage2_hold_ns == 0ull);

    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, 16000000ull) == SHENG_CPU_MASK_SHED_A710_1);
    assert(st.stage2_clip_armed == 1u);
    assert(sheng_gold_shed_update(&st, 3u, 1, 1, 950u, 1, 1, 3u, 0u, UINT64_MAX) == SHENG_CPU_MASK_SHED_A710_2);
    assert(st.active == 2u && st.stage2_clip_armed == 0u);
}

static void test_idle_framing_and_mem_tier(void)
{
    assert(sheng_cpufreq_heavy_framing(1, 0, 240u, 40u, 380u) == 0);
    assert(sheng_cpufreq_mem_tier(1, 0, 0, 80u, 240u, 40u, 380u) == 0u);

    assert(sheng_cpufreq_heavy_framing(1, 1, 120u, 40u, 250u) == 0);
    assert(sheng_cpufreq_mem_tier(1, 0, 1, 80u, 120u, 40u, 250u) == 1u);

    assert(sheng_cpufreq_heavy_framing(1, 0, 200u, 350u, 700u) == 1);
    assert(sheng_cpufreq_heavy_framing(1, 0, 400u, 100u, 800u) == 1);
    assert(sheng_cpufreq_heavy_framing(1, 0, 300u, 250u, 1800u) == 1);
    assert(sheng_cpufreq_mem_tier(1, 1, 0, 200u, 350u, 400u, 1200u) == 2u);

    assert(sheng_cpufreq_mem_tier(0, 1, 1, 900u, 900u, 900u, 5000u) == 0u);

    assert(sheng_cpufreq_mem_tier_framing_floor(0u, 1, 1, 0u) == 0u);
    assert(sheng_cpufreq_mem_tier_framing_floor(0u, 1, 1, 1u) == 1u);
    assert(sheng_cpufreq_mem_tier_framing_floor(0u, 1, 0, 1u) == 0u);
    assert(sheng_cpufreq_mem_tier_framing_floor(0u, 0, 1, 2u) == 0u);
    assert(sheng_cpufreq_mem_tier_framing_floor(1u, 1, 1, 2u) == 2u);
    assert(sheng_cpufreq_mem_tier_framing_floor(2u, 1, 1, 1u) == 2u);
    assert(sheng_cpufreq_mem_tier_framing_floor(0u, 1, 1, 9u) == 2u);
}

int main(void)
{
    test_cpu_thermal_caps();
    test_idle_framing_and_mem_tier();
    test_d0_framing_cap();
    test_d1_lmh_cap();
    test_gold_shed_policy();
    test_gpu_thermal_and_dcvs();
    test_snapshot_freshness();
    printf("PASS: thermal_policy_host\n");
    return 0;
}
