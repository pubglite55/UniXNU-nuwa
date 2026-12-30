/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Pure-C ACK/SM8550-aligned thermal and DCVS policy helpers shared by CpuFreqProbe.cpp and GpuPowerProbe.cpp
 * and exercised directly by host ASan/UBSan tests. Nothing here touches hardware registers. */
#ifndef SHENG_THERMAL_POLICY_H
#define SHENG_THERMAL_POLICY_H
#include <stdint.h>
#include "ThermalProbe.h"

#ifndef SHENG_THERMAL_RO_CONST
#ifdef __APPLE__
#define SHENG_THERMAL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_THERMAL_RO_CONST
#endif
#endif

/* Check thermal snapshot freshness, tolerating <= 100 ms forward clock skew if samplerThread published
 * concurrently after a reader sampled its own timestamp. */
static inline int sheng_thermal_snapshot_fresh(
    uint32_t sample_count,
    uint64_t sample_ns,
    uint64_t now_ns,
    uint64_t max_age_ns)
{
    if (!sample_count || !sample_ns) return 0;
    if (now_ns >= sample_ns) return (now_ns - sample_ns) <= max_age_ns;
    return (sample_ns - now_ns) <= 100000000ull;
}

/* Update DDR/mem-thermal hysteresis state (Xiaomi 13 Pro / SM8550 handheld envelope: trip 80 C, clear < 75 C). */
static inline void sheng_thermal_mem_update(int *active, int32_t mem_mc)
{
    if (!active) return;
    if (mem_mc == THERMAL_NONE) {
        *active = 0;
    } else if (mem_mc >= 80000) {
        *active = 1;
    } else if (mem_mc < 75000) {
        *active = 0;
    }
}

/* Distinguish genuine heavy rendering from light 60 Hz compositor/spinner/clock redraws so
 * idle 60 Hz GPU submits (e.g. d1=24%, d2=4%) do not pin Prime X3 at 2.96 GHz, L3 at 1.80 GHz,
 * and LPDDR5X at Tier 2 (68.8 GB/s + ACV perfmode). */
static inline int sheng_cpufreq_heavy_framing(
    int framing,
    int boost,
    uint32_t d1_busy_pm,
    uint32_t d2_busy_pm,
    uint32_t sum_busy_pm)
{
    if (!framing) return 0;
    if (d2_busy_pm >= 350u || d1_busy_pm >= 400u || sum_busy_pm >= 1800u) return 1;
    if (boost && (d2_busy_pm >= 150u || d1_busy_pm >= 200u)) return 1;
    return 0;
}

/* Decide shared L3 + LPDDR5X/ACV memory BCM tier (0=min, 1=mid, 2=max). */
static inline uint32_t sheng_cpufreq_mem_tier(
    int display_on,
    int heavy_framing,
    int boost,
    uint32_t d0_busy_pm,
    uint32_t d1_busy_pm,
    uint32_t d2_busy_pm,
    uint32_t sum_busy_pm)
{
    if (!display_on) return 0u;
    if (heavy_framing || d2_busy_pm >= 550u || d1_busy_pm >= 550u || sum_busy_pm >= 3000u) return 2u;
    if (boost || d2_busy_pm >= 250u || d1_busy_pm >= 300u || d0_busy_pm >= 500u || sum_busy_pm >= 1500u) return 1u;
    return 0u;
}

/* Optional display-on framing floor for the shared memory tier (0 = historical policy).
 * `cpufreq-mem-tier-framing-min=1` keeps the L3/LPDDR5X/ACV BCM vote at mid tier while GPU frames
 * are in flight, so DPU direct scanout fetch is not starved by a minimum-tier memory vote when
 * the GPU is the only heavy client (e.g. LLCC disabled). Values clamp to 0..2. */
static inline uint32_t sheng_cpufreq_mem_tier_framing_floor(
    uint32_t tier,
    int display_on,
    int framing,
    uint32_t min_tier)
{
    if (!display_on || !framing || min_tier == 0u) return tier;
    if (min_tier > 2u) min_tier = 2u;
    return tier < min_tier ? min_tier : tier;
}

/* Domain-aware active thermal cap (% of non-turbo max), tuned for Xiaomi 13 Pro (nuwa) handheld chassis:
 * - Board safety overrides always win: SLEEPING (4) -> E floor / P 50%; TRAPPING (3) -> E floor / P 65%.
 * - E-cluster (d0, 3xA510) sheds power FIRST (72/76/80 C domain or 78/82/86 C p_hot), freeing SoC thermal
 *   budget for Gold (d1) and Prime X3 (d2) before chassis skin/battery temperatures climb past ~37 C.
 * - Gold (d1) stays 100% below 78 C and ramps smoothly 100% -> 60% across 78..88 C (HW LMh regulates sub-ms).
 * - Prime (d2) stays 100% below 80 C and ramps smoothly 100% -> 60% across 80..90 C.
 * - DDR mem-thermal active (>= 80 C, clears < 75 C) bounds d1/d2 to <= 80% and d0 to <= 66%. */
static inline uint32_t sheng_thermal_domain_cap_pct(
    unsigned domain,
    int32_t domain_mc,
    int32_t p_hot_mc,
    uint32_t pressure_level,
    int p_lmh_active,
    int e_shed_enabled,
    int mem_thermal_active)
{
    if (pressure_level >= 4u) return domain == 0u ? 0u : 50u;
    if (pressure_level == 3u) return domain == 0u ? 0u : 65u;

    uint32_t pct = 100u;
    if (domain == 0u) {
        if (e_shed_enabled) {
            /* A510 (d0) sits on separate VDD_APC0 rail: decouple from VDD_APC1 p_lmh_active and mild
             * p_hot_mc (< 78 C) so spilled workers stay snappy when cool, then shed progressively on
             * handheld soak (72/76/80 C d0 or 78/82/86 C p_hot). */
            (void)p_lmh_active;
            if ((domain_mc != THERMAL_NONE && domain_mc >= 80000) ||
                (p_hot_mc != THERMAL_NONE && p_hot_mc >= 86000)) {
                pct = 73u; /* >= 1459.2 MHz on 2016 MHz LUT */
            } else if ((domain_mc != THERMAL_NONE && domain_mc >= 76000) ||
                       (p_hot_mc != THERMAL_NONE && p_hot_mc >= 82000)) {
                pct = 83u; /* >= 1670.4 MHz on 2016 MHz LUT */
            } else if ((domain_mc != THERMAL_NONE && domain_mc >= 72000) ||
                       (p_hot_mc != THERMAL_NONE && p_hot_mc >= 78000)) {
                pct = 89u; /* >= 1785.6 MHz on 2016 MHz LUT */
            }
        } else if (domain_mc != THERMAL_NONE && domain_mc >= 78000) {
            if (domain_mc >= 88000) pct = 60u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 78000) * 40ull) / 10000ull);
        }
        if (mem_thermal_active && pct > 66u) pct = 66u;
        return pct;
    }

    if (domain == 1u) {
        if (domain_mc != THERMAL_NONE && domain_mc >= 78000) {
            if (domain_mc >= 88000) pct = 60u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 78000) * 40ull) / 10000ull);
        }
    } else {
        if (domain_mc != THERMAL_NONE && domain_mc >= 80000) {
            if (domain_mc >= 90000) pct = 60u;
            else pct = 100u - (uint32_t)(((uint64_t)(domain_mc - 80000) * 40ull) / 10000ull);
        }
    }

    if (mem_thermal_active && pct > 80u) pct = 80u;
    return pct;
}

/* Convert domain thermal cap percentage to kHz, always preserving the spinlock-safe E-cluster floor. */
static inline uint32_t sheng_thermal_domain_cap_khz(
    unsigned domain,
    uint32_t non_turbo_max_khz,
    uint32_t e_floor_khz,
    int32_t domain_mc,
    int32_t p_hot_mc,
    uint32_t pressure_level,
    int p_lmh_active,
    int e_shed_enabled,
    int mem_thermal_active)
{
    const uint32_t pct = sheng_thermal_domain_cap_pct(
        domain, domain_mc, p_hot_mc, pressure_level, p_lmh_active, e_shed_enabled, mem_thermal_active);
    uint64_t cap = ((uint64_t)non_turbo_max_khz * (uint64_t)pct) / 100ull;
    if (domain == 0u && e_floor_khz && non_turbo_max_khz >= 1500000u && cap < e_floor_khz) {
        cap = e_floor_khz;
    }
    if (cap > non_turbo_max_khz) cap = non_turbo_max_khz;
    return (uint32_t)cap;
}

/* R11: Efficiency-knee cap for A510 (d0) during active framing/gold_shed so 3xA510 never hits the
 * 1785-2016 MHz V^2*f cliff that steals 365-614 MHz from Prime X3 (d2) via SM8550 package power LMh. */
static inline uint32_t sheng_d0_framing_cap_khz(
    uint32_t non_turbo_max_khz,
    uint32_t e_floor_khz,
    int enabled,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    int d2_severe_clip,
    int p_lmh_active,
    unsigned gold_shed_level)
{
    if (!enabled || (!framing && !gold_shed_level) || d2_busy_pm < 500u || non_turbo_max_khz < 1500000u)
        return non_turbo_max_khz;
    uint32_t cap = 1344000u;
    if (d2_severe_clip) cap = 902400u;
    else if (d2_clipped || p_lmh_active) cap = 1017600u;
    if (e_floor_khz && cap < e_floor_khz) cap = e_floor_khz;
    if (cap > non_turbo_max_khz) cap = non_turbo_max_khz;
    return cap;
}

/* R6/R11: LMh/load-reactive Gold (d1) anti-overvoltage cap protecting Prime X3 (d2) on shared VDD_APC1. */
static inline uint32_t sheng_d1_lmh_cap_khz(
    uint32_t non_turbo_max_khz,
    uint32_t cap_khz,
    int enabled,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    unsigned d1_hot_cores,
    int32_t p_hot_mc,
    unsigned gold_shed_level)
{
    if (!enabled || (!framing && !gold_shed_level) || d2_busy_pm < 500u || non_turbo_max_khz < 2000000u)
        return non_turbo_max_khz;
    uint32_t base = cap_khz ? cap_khz : 2323200u;
    if (base < 2188800u) base = 2188800u;
    if (base > non_turbo_max_khz) base = non_turbo_max_khz;
    const uint32_t tighter = base > 2188800u ? 2188800u : base;

    if (gold_shed_level >= 1u && d2_clipped) {
        const uint32_t shed_clip_cap = 2054400u;
        return shed_clip_cap < non_turbo_max_khz ? shed_clip_cap : non_turbo_max_khz;
    }
    if (d2_clipped || d1_hot_cores >= 3u) {
        return tighter < non_turbo_max_khz ? tighter : non_turbo_max_khz;
    }
    if (d1_hot_cores >= 2u || gold_shed_level != 0u) {
        if (p_hot_mc != THERMAL_NONE && p_hot_mc >= 85000) {
            return tighter < non_turbo_max_khz ? tighter : non_turbo_max_khz;
        }
        return base;
    }
    if (p_hot_mc != THERMAL_NONE && p_hot_mc >= 90000) {
        const uint32_t warm_cap = 2457600u;
        return warm_cap < non_turbo_max_khz ? warm_cap : non_turbo_max_khz;
    }
    return non_turbo_max_khz;
}

/* R12: 0xBFu-fixed-default Gold WFI core-parking policy for SM8550 VDD_APC1. */
#define SHENG_CPU_MASK_ALL         0xFFu
#define SHENG_CPU_MASK_SHED_A710_1 0xBFu
#define SHENG_CPU_MASK_SHED_A710_2 0x9Fu

struct sheng_gold_shed_state {
    uint8_t active;
    uint8_t stage2_clip_armed;
    uint64_t hold_ns;
    uint64_t stage2_clip_ns;
    uint64_t stage2_hold_ns;
};

static inline uint32_t sheng_gold_shed_update(
    struct sheng_gold_shed_state *st,
    unsigned shed_mode,
    int ready,
    int framing,
    uint32_t d2_busy_pm,
    int d2_clipped,
    int d2_stage2_clip,
    unsigned d1_hot_cores,
    uint32_t pressure_level,
    uint64_t dt_ns)
{
    if (!st) return SHENG_CPU_MASK_ALL;
    if (shed_mode == 0u || !ready || pressure_level >= 3u) {
        st->active = 0u;
        st->stage2_clip_armed = 0u;
        st->hold_ns = 0ull;
        st->stage2_clip_ns = 0ull;
        st->stage2_hold_ns = 0ull;
        return SHENG_CPU_MASK_ALL;
    }
    const uint8_t init_level = (shed_mode == 2u) ? 2u : 1u;
    if (!st->active) {
        if (framing && d2_busy_pm >= 500u && (d2_clipped || d1_hot_cores >= 3u)) {
            st->active = init_level;
            st->stage2_clip_armed = 0u;
            st->hold_ns = 1000000000ull;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = (init_level == 2u) ? 1500000000ull : 0ull;
            return (st->active >= 2u) ? SHENG_CPU_MASK_SHED_A710_2 : SHENG_CPU_MASK_SHED_A710_1;
        }
        return SHENG_CPU_MASK_ALL;
    }
    if (framing && d2_busy_pm >= 400u) {
        st->hold_ns = 1000000000ull;
        if (shed_mode == 2u) {
            st->active = 2u;
            st->stage2_clip_armed = 0u;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = 1500000000ull;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        if (shed_mode == 1u) {
            st->active = 1u;
            st->stage2_clip_armed = 0u;
            st->stage2_clip_ns = 0ull;
            st->stage2_hold_ns = 0ull;
            return SHENG_CPU_MASK_SHED_A710_1;
        }
        if (st->active == 1u) {
            if (d2_stage2_clip) {
                if (!st->stage2_clip_armed) {
                    st->stage2_clip_armed = 1u;
                } else if (dt_ns >= 800000000ull - st->stage2_clip_ns) {
                    st->active = 2u;
                    st->stage2_clip_armed = 0u;
                    st->stage2_clip_ns = 0ull;
                    st->stage2_hold_ns = 1500000000ull;
                    return SHENG_CPU_MASK_SHED_A710_2;
                } else {
                    st->stage2_clip_ns += dt_ns;
                }
            } else {
                st->stage2_clip_armed = 0u;
                st->stage2_clip_ns = st->stage2_clip_ns > dt_ns ? st->stage2_clip_ns - dt_ns : 0ull;
            }
            return SHENG_CPU_MASK_SHED_A710_1;
        }
        if (d2_stage2_clip || d2_clipped) {
            st->stage2_hold_ns = 1500000000ull;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        if (st->stage2_hold_ns > dt_ns) {
            st->stage2_hold_ns -= dt_ns;
            return SHENG_CPU_MASK_SHED_A710_2;
        }
        st->active = 1u;
        st->stage2_clip_armed = 0u;
        st->stage2_clip_ns = 0ull;
        st->stage2_hold_ns = 0ull;
        return SHENG_CPU_MASK_SHED_A710_1;
    }
    st->stage2_clip_armed = 0u;
    st->stage2_clip_ns = 0ull;
    if (shed_mode >= 3u && st->active >= 2u) {
        if (st->stage2_hold_ns > dt_ns) {
            st->stage2_hold_ns -= dt_ns;
        } else {
            st->active = 1u;
            st->stage2_hold_ns = 0ull;
        }
    }
    if (st->hold_ns > dt_ns) {
        st->hold_ns -= dt_ns;
        return (st->active >= 2u) ? SHENG_CPU_MASK_SHED_A710_2 : SHENG_CPU_MASK_SHED_A710_1;
    }
    st->active = 0u;
    st->hold_ns = 0ull;
    st->stage2_hold_ns = 0ull;
    return SHENG_CPU_MASK_ALL;
}

/* GPU DCVS thermal ceiling state with 2 C hysteresis (Adreno 740 OPP 1..8: 220..680 MHz). */
struct sheng_gpu_thermal_state {
    uint8_t tier;
};

static inline unsigned sheng_gpu_thermal_cap_level(
    struct sheng_gpu_thermal_state *st,
    int32_t gpu_mc,
    uint32_t pressure_level,
    unsigned top_level,
    int thermal_enabled)
{
    unsigned cap = top_level < 1u ? 1u : top_level;
    if (thermal_enabled && st) {
        static const int32_t kTrips[3] SHENG_THERMAL_RO_CONST = {72000, 76000, 80000};
        static const uint8_t kTierCap[4] SHENG_THERMAL_RO_CONST = {8u, 7u, 6u, 4u};
        static const int32_t kHyst = 2000;
        unsigned tier = 0u;
        if (gpu_mc != THERMAL_NONE) {
            for (unsigned t = 0u; t < 3u; ++t) {
                const int32_t thr = st->tier > t ? kTrips[t] - kHyst : kTrips[t];
                if (gpu_mc < thr) break;
                tier = t + 1u;
            }
        }
        st->tier = (uint8_t)tier;
        if (kTierCap[tier] < cap) cap = kTierCap[tier];
        if (pressure_level == 3u && cap > 4u) cap = 4u;
    }
    /* Always enforce SLEEPING (4) safety clamp even when the progressive GPU thermal curve is disabled. */
    if (pressure_level >= 4u && cap > 1u) cap = 1u;
    return cap < 1u ? 1u : cap;
}

/* Decide GPU OPP level for one DCVS window; thermal_cap always overrides floor, touch boost, and wake boost. */
struct sheng_gpu_dcvs_decision {
    unsigned want;
    unsigned reason;
    unsigned down;
    int rested;
};

static inline unsigned sheng_gpu_level_for_mhz(const uint32_t *mhz_table, unsigned top_level, uint64_t mhz)
{
    unsigned l = 1u;
    while (l < top_level && mhz_table[l] < mhz) ++l;
    return l;
}

static inline struct sheng_gpu_dcvs_decision sheng_gpu_dcvs_decide(
    const uint32_t *mhz_table,
    unsigned top_level,
    unsigned cur,
    unsigned floor,
    unsigned active_floor,
    unsigned thermal_cap,
    unsigned down,
    unsigned hold,
    uint64_t sum_busy,
    uint64_t sum_ns,
    uint64_t run_ns,
    uint64_t need,
    uint64_t peak,
    uint64_t quiet_ns,
    int light_active,
    int span_active,
    int display_bound,
    int touch_boost,
    int wake_boost)
{
    struct sheng_gpu_dcvs_decision out = {cur, 0u, down, 0};
    if (sum_ns && (sum_busy * 100ull > sum_ns * 85ull || run_ns >= 32000000ull || display_bound)) {
        out.want = top_level;
        out.reason = 1u;
    } else {
        const unsigned need_lvl = sheng_gpu_level_for_mhz(mhz_table, top_level, (need * 115ull) / 100ull);
        if (need_lvl > cur) {
            out.want = need_lvl;
            out.reason = 2u;
        } else if (light_active || span_active) {
            const unsigned min_active = light_active ? active_floor : floor;
            if (cur < min_active) {
                out.want = min_active;
                out.reason = 2u;
            } else if (cur > min_active && peak * 100ull <= (uint64_t)mhz_table[cur - 1u] * 85ull) {
                out.down = down + 1u;
                if (out.down >= 4u + hold) {
                    out.want = cur - 1u;
                    out.reason = 3u;
                }
            } else {
                out.down = 0u;
            }
        } else {
            if (quiet_ns >= 400000000ull) {
                out.want = floor;
                out.reason = 4u;
                out.rested = 1;
            }
        }
    }
    if (touch_boost) {
        out.want = top_level;
        out.reason = 5u;
    } else if (wake_boost) {
        const uint64_t wake_mhz = (uint64_t)mhz_table[cur] * 2ull > 578ull ? (uint64_t)mhz_table[cur] * 2ull : 578ull;
        const unsigned wake = sheng_gpu_level_for_mhz(mhz_table, top_level, wake_mhz);
        if (out.want < wake) {
            out.want = wake;
            out.reason = 6u;
        }
    }
    if (out.want < floor) {
        out.want = floor;
        out.reason = 7u;
    }
    if (thermal_cap >= 1u && out.want > thermal_cap) {
        out.want = thermal_cap;
        out.reason = 3u;
    }
    return out;
}

#endif
