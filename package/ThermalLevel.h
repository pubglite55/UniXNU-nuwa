/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The thermal pressure level macOS/iOS gets from the board's temperatures: the wire format of the service thermalmonitord reads it from,
 * the mapping from ThermalProbe.h's group temperatures to a level, and the boot log row, as data and arithmetic a host test can run
 * (tests/thermallevel_host.c). ThermalLevel.cpp is the service. */
#ifndef SHENG_THERMAL_LEVEL_H
#define SHENG_THERMAL_LEVEL_H
#include "ThermalProbe.h"

#ifndef SHENG_THERMAL_RO_CONST
#ifdef __APPLE__
#define SHENG_THERMAL_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_THERMAL_RO_CONST
#endif
#endif

/* The service's selectors and sizes. */
enum {
    THERMAL_LEVEL_SEL_COUNT = 0, THERMAL_LEVEL_SEL_KEYS = 1, THERMAL_LEVEL_SEL_VALUES = 2, THERMAL_LEVEL_SEL_WRITE = 3,
    THERMAL_LEVEL_SELECTORS = 4,                /* answered here; Apple's 4 to 6 read SMC keys this board does not have */
    THERMAL_LEVEL_SLOTS = 15,
    THERMAL_LEVEL_ARRAY_BYTES = 4 * THERMAL_LEVEL_SLOTS,
    THERMAL_LEVEL_WRITE_BYTES = 88,             /* one count byte, then at 8 up to five pairs of a key code and a value, 8 bytes each */
    THERMAL_LEVEL_WRITE_PAIRS = 5,
    THERMAL_LEVEL_KEYS = 1                      /* the keys this service has */
};
#define THERMAL_LEVEL_KEY_MTPL 0x6d54504cu      /* 'mTPL' */
#define THERMAL_LEVEL_ENTITLEMENT "com.apple.private.smcsensor.user-access"

/* OSThermalPressureLevel of macOS/iOS (libkern/OSThermalNotification.h). */
enum {
    THERMAL_LEVEL_NOMINAL = 0, THERMAL_LEVEL_MODERATE = 1, THERMAL_LEVEL_HEAVY = 2, THERMAL_LEVEL_TRAPPING = 3, THERMAL_LEVEL_SLEEPING = 4
};
static const char *const thermal_level_name[5] = {"nominal", "moderate", "heavy", "trapping", "sleeping"};

/* Handheld thermal pressure mapping (Xiaomi 13 Pro / SM8550):
 *   CPU cores  80 (2) passive   86 (2) passive   100 (1) critical
 *   GPU        76 (1) passive   82 (1) hot       100 (1) critical      degrees Celsius (hysteresis) */
enum {THERMAL_LEVEL_INPUTS = 4, THERMAL_LEVEL_TRIPS = 3, THERMAL_LEVEL_STALE_ROUNDS = 3};
struct thermal_level_trip {int32_t mc, hysteresis_mc;};
static const uint8_t thermal_level_input_group[THERMAL_LEVEL_INPUTS] SHENG_THERMAL_RO_CONST = {
    THERMAL_GROUP_CPU_D0, THERMAL_GROUP_CPU_D1, THERMAL_GROUP_CPU_D2, THERMAL_GROUP_GPU
};
static const struct thermal_level_trip thermal_level_cpu_trips[THERMAL_LEVEL_TRIPS] SHENG_THERMAL_RO_CONST = {{80000, 2000}, {86000, 2000}, {100000, 1000}};
static const struct thermal_level_trip thermal_level_gpu_trips[THERMAL_LEVEL_TRIPS] SHENG_THERMAL_RO_CONST = {{76000, 1000}, {82000, 1000}, {100000, 1000}};
static inline const struct thermal_level_trip *thermal_level_trips_of(unsigned input)
{
    return thermal_level_input_group[input] == THERMAL_GROUP_GPU ? thermal_level_gpu_trips : thermal_level_cpu_trips;
}

/* One input: the trip points crossed, given how many were crossed before.
 * Transient missing reading (THERMAL_NONE) preserves previously crossed trips instead of clearing limits. */
static inline unsigned thermal_level_input(unsigned crossed, int32_t mc, const struct thermal_level_trip *trips)
{
    unsigned level = 0;
    if (mc == THERMAL_NONE) return crossed;
    for (unsigned t = 0; t < THERMAL_LEVEL_TRIPS; ++t) {
        const int32_t threshold = crossed > t ? trips[t].mc - trips[t].hysteresis_mc : trips[t].mc;
        if (mc < threshold) break;
        level = t + 1;
    }
    return level;
}

struct thermal_level_state {
    uint8_t crossed[THERMAL_LEVEL_INPUTS];      /* trip points each input has crossed */
    int32_t mc[THERMAL_LEVEL_INPUTS];           /* the readings the level was made from; THERMAL_NONE: not used */
    uint8_t level, highest;                     /* now, and the highest since start */
    uint32_t rounds, changes;                   /* levels computed, and how often the level changed */
    uint32_t last_samples, same_samples, stale; /* the probe's sample count, rounds it has not moved, rounds computed without readings */
};
static inline void thermal_level_init(struct thermal_level_state *s)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_INPUTS; ++i) {s->crossed[i] = 0; s->mc[i] = THERMAL_NONE;}
    s->level = s->highest = 0;
    s->rounds = s->changes = s->last_samples = s->same_samples = s->stale = 0;
}

static inline unsigned thermal_level_step(struct thermal_level_state *s, const int32_t groups[THERMAL_GROUPS], int sampled, uint32_t samples)
{
    if (s->rounds && samples == s->last_samples) {
        if (s->same_samples < THERMAL_LEVEL_STALE_ROUNDS) s->same_samples++;
    } else s->same_samples = 0;
    s->last_samples = samples;
    const int usable = sampled && s->same_samples < THERMAL_LEVEL_STALE_ROUNDS;
    unsigned level = 0;
    for (unsigned i = 0; i < THERMAL_LEVEL_INPUTS; ++i) {
        if (!usable) {
            s->mc[i] = THERMAL_NONE;
            s->crossed[i] = 0;
            continue;
        }
        const int32_t mc = groups[thermal_level_input_group[i]];
        s->mc[i] = mc;
        s->crossed[i] = (uint8_t)thermal_level_input(s->crossed[i], mc, thermal_level_trips_of(i));
        if (s->crossed[i] > level) level = s->crossed[i];
    }
    if (!usable) s->stale++;
    if (level != s->level) s->changes++;
    if (level > s->highest) s->highest = (uint8_t)level;
    s->level = (uint8_t)level;
    s->rounds++;
    return level;
}

static inline void thermal_level_fill_keys(uint32_t out[THERMAL_LEVEL_SLOTS])
{
    for (unsigned i = 0; i < THERMAL_LEVEL_SLOTS; ++i) out[i] = 0;
    out[0] = THERMAL_LEVEL_KEY_MTPL;
}
static inline void thermal_level_fill_values(uint32_t out[THERMAL_LEVEL_SLOTS], unsigned level)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_SLOTS; ++i) out[i] = 0;
    out[0] = level;
}

enum {THERMAL_LEVEL_CLIENTS = 4, THERMAL_LEVEL_WRITTEN = 4};
struct thermal_level_use {
    uint32_t opens, refused, closes;            /* refused: the caller lacks the entitlement */
    struct {int32_t pid; uint32_t reads;} client[THERMAL_LEVEL_CLIENTS];
    uint32_t other_reads;                       /* value reads by clients beyond the table */
    uint32_t counts, lists;                     /* selectors 0 and 1 */
    uint32_t writes, write_keys, bad_writes;    /* selector 3: requests, keys in them, requests with a bad count */
    uint32_t written[THERMAL_LEVEL_WRITTEN];    /* the last distinct key codes a client wrote: keys this service does not have */
    uint32_t unsupported, last_unsupported;     /* other selectors, and the last one */
};
static inline void thermal_level_use_read(struct thermal_level_use *u, int32_t pid)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_CLIENTS; ++i) {
        if (u->client[i].reads && u->client[i].pid != pid) continue;
        u->client[i].pid = pid;
        u->client[i].reads++;
        return;
    }
    u->other_reads++;
}
static inline int thermal_level_use_write(struct thermal_level_use *u, const uint8_t *request)
{
    const unsigned pairs = request[0];
    u->writes++;
    if (pairs > THERMAL_LEVEL_WRITE_PAIRS) {u->bad_writes++; return 0;}
    for (unsigned p = 0; p < pairs; ++p) {
        const uint8_t *at = request + 8 + 16 * p;
        const uint32_t key = (uint32_t)at[0] | (uint32_t)at[1] << 8 | (uint32_t)at[2] << 16 | (uint32_t)at[3] << 24;
        unsigned known = 0;
        u->write_keys++;
        for (unsigned i = 0; i < THERMAL_LEVEL_WRITTEN; ++i) known |= u->written[i] == key;
        if (known) continue;
        for (unsigned i = THERMAL_LEVEL_WRITTEN - 1; i > 0; --i) u->written[i] = u->written[i - 1];
        u->written[0] = key;
    }
    return 1;
}

static inline unsigned thermal_level_put_key(char *row, unsigned n, unsigned size, uint32_t key)
{
    char text[5];
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned c = key >> (24 - 8 * i) & 0xff;
        text[i] = c > 0x20 && c < 0x7f ? (char)c : '?';
    }
    text[4] = 0;
    return thermal_put(row, n, size, "%s", text);
}

static inline unsigned thermal_level_row(char *row, unsigned size, int state, const struct thermal_level_state *s,
                                         const struct thermal_level_use *u)
{
    static const char fmt_head[] SHENG_THERMAL_RO_CONST = "[thermal level] st=%d level=%u %s from";
    static const char fmt_stats[] SHENG_THERMAL_RO_CONST = " | n=%u high=%u chg=%u stale=%u | open %u/%u/%u | reads";
    static const char fmt_counts[] SHENG_THERMAL_RO_CONST = " +%u | count %u list %u | write %u/%u/%u";
    static const char fmt_other[] SHENG_THERMAL_RO_CONST = " | other %u/%u";
    unsigned n = thermal_put(row, 0, size, fmt_head, state, s->level,
                             s->level < 5 ? thermal_level_name[s->level] : "?");
    for (unsigned i = 0; i < THERMAL_LEVEL_INPUTS; ++i) {
        n = thermal_put(row, n, size, " %s ", thermal_group_name[thermal_level_input_group[i]]);
        n = thermal_put_degrees(row, n, size, s->mc[i]);
    }
    n = thermal_put(row, n, size, fmt_stats, s->rounds, s->highest, s->changes, s->stale,
                    u->opens, u->refused, u->closes);
    for (unsigned i = 0; i < THERMAL_LEVEL_CLIENTS; ++i)
        if (u->client[i].reads) n = thermal_put(row, n, size, " %d:%u", u->client[i].pid, u->client[i].reads);
    n = thermal_put(row, n, size, fmt_counts, u->other_reads, u->counts, u->lists, u->writes, u->write_keys,
                    u->bad_writes);
    for (unsigned i = 0; i < THERMAL_LEVEL_WRITTEN; ++i)
        if (u->written[i]) {
            n = thermal_put(row, n, size, " ");
            n = thermal_level_put_key(row, n, size, u->written[i]);
        }
    return thermal_put(row, n, size, fmt_other, u->unsupported, u->last_unsupported);
}

/* Multi-source thermal fusion: extends CPU/GPU die readings with TSENS CPUSS/OTHER and physical
 * battery pack temperature (native_battery_stats[4], 0.01 C), plus sustained critical overtemp
 * admission to THERMAL_LEVEL_SLEEPING (4) and IOPMrootDomain mapping.
 *
 * MiCode parity (kalama-thermal.dtsi / thermal-normal.conf): [MONITOR-BAT] /
 * BATT_CHG_CTRL_LIM (native_charger_stats[10], 0..15) throttles charging current only and
 * MUST NOT elevate OSThermalPressureLevel. */
enum {
    THERMAL_LEVEL_EXT_CPUSS = 0,
    THERMAL_LEVEL_EXT_OTHER = 1,
    THERMAL_LEVEL_EXT_BATT = 2,
    THERMAL_LEVEL_EXT_CHG = 3,
    THERMAL_LEVEL_EXT_SOURCES = 4,
    THERMAL_LEVEL_SOC_CRIT_MC = 100000,
    THERMAL_LEVEL_SOC_CRIT_RESUME_MC = 97000,
    THERMAL_LEVEL_BATT_CRIT_MC = 47000,
    THERMAL_LEVEL_BATT_CRIT_RESUME_MC = 45000
};
#define THERMAL_LEVEL_CRIT_HOLD_NS UINT64_C(3000000000)

static const struct thermal_level_trip thermal_level_cpuss_trips[THERMAL_LEVEL_TRIPS] SHENG_THERMAL_RO_CONST = {{80000, 2000}, {86000, 2000}, {98000, 2000}};
static const struct thermal_level_trip thermal_level_other_trips[THERMAL_LEVEL_TRIPS] SHENG_THERMAL_RO_CONST = {{76000, 2000}, {83000, 2000}, {95000, 2000}};
static const struct thermal_level_trip thermal_level_batt_trips[THERMAL_LEVEL_TRIPS] SHENG_THERMAL_RO_CONST = {{39000, 1500}, {42000, 1500}, {45000, 1500}};

struct thermal_level_ext_input {
    int32_t batt_mc;        /* battery pack temperature in millidegrees C, or THERMAL_NONE */
    int32_t charger_level;  /* telemetry-only: BATT_CHG_CTRL_LIM (charging current only; never drives pressure) */
    uint64_t now_ns;        /* monotonic timestamp in nanoseconds */
};

struct thermal_level_ext_state {
    uint8_t crossed[THERMAL_LEVEL_EXT_SOURCES];
    int32_t reading[THERMAL_LEVEL_EXT_SOURCES];
    uint8_t crit_active;
    uint8_t sleeping;
    uint64_t crit_since_ns;
};

static inline void thermal_level_ext_init(struct thermal_level_ext_state *ext)
{
    for (unsigned i = 0; i < THERMAL_LEVEL_EXT_SOURCES; ++i) {
        ext->crossed[i] = 0;
        ext->reading[i] = THERMAL_NONE;
    }
    ext->crit_active = 0;
    ext->sleeping = 0;
    ext->crit_since_ns = 0;
}

static inline int32_t thermal_level_batt_mc_from_stats(int32_t stage, int32_t flags, int32_t temp_c100)
{
    if (stage < 3 || !(flags & 1) || temp_c100 == 0 || temp_c100 < -4000 || temp_c100 > 9000) return THERMAL_NONE;
    return temp_c100 * 10;
}

static inline int32_t thermal_level_charger_from_stats(int32_t chg_level)
{
    return chg_level >= 0 ? chg_level : THERMAL_NONE;
}

static inline uint32_t thermal_level_iopm_warning(unsigned level)
{
    switch (level) {
    case THERMAL_LEVEL_NOMINAL:  return 0u;
    case THERMAL_LEVEL_MODERATE: return 0u;
    case THERMAL_LEVEL_HEAVY:    return 0u;
    case THERMAL_LEVEL_TRAPPING: return 100u;
    case THERMAL_LEVEL_SLEEPING: return 110u;
    default:                     return 0u;
    }
}

static inline unsigned thermal_level_step_multi(
    struct thermal_level_state *s,
    struct thermal_level_ext_state *ext,
    const int32_t groups[THERMAL_GROUPS],
    int sampled,
    uint32_t samples,
    const struct thermal_level_ext_input *in)
{
    const uint8_t prev_level = s->level;
    const uint32_t prev_changes = s->changes;
    unsigned level = thermal_level_step(s, groups, sampled, samples);
    const int soc_usable = sampled && s->same_samples < THERMAL_LEVEL_STALE_ROUNDS;

    const int32_t cpuss_mc = soc_usable ? groups[THERMAL_GROUP_CPUSS] : THERMAL_NONE;
    const int32_t other_mc = soc_usable ? groups[THERMAL_GROUP_OTHER] : THERMAL_NONE;
    const int32_t batt_mc = in ? in->batt_mc : THERMAL_NONE;
    const int32_t chg_lvl = (in && in->charger_level >= 0) ? in->charger_level : THERMAL_NONE;

    ext->reading[THERMAL_LEVEL_EXT_CPUSS] = cpuss_mc;
    ext->reading[THERMAL_LEVEL_EXT_OTHER] = other_mc;
    ext->reading[THERMAL_LEVEL_EXT_BATT] = batt_mc;
    ext->reading[THERMAL_LEVEL_EXT_CHG] = chg_lvl;

    ext->crossed[THERMAL_LEVEL_EXT_CPUSS] = (uint8_t)thermal_level_input(ext->crossed[THERMAL_LEVEL_EXT_CPUSS], cpuss_mc, thermal_level_cpuss_trips);
    ext->crossed[THERMAL_LEVEL_EXT_OTHER] = (uint8_t)thermal_level_input(ext->crossed[THERMAL_LEVEL_EXT_OTHER], other_mc, thermal_level_other_trips);
    ext->crossed[THERMAL_LEVEL_EXT_BATT] = (uint8_t)thermal_level_input(ext->crossed[THERMAL_LEVEL_EXT_BATT], batt_mc, thermal_level_batt_trips);
    ext->crossed[THERMAL_LEVEL_EXT_CHG] = 0u;

    for (unsigned i = 0; i < THERMAL_LEVEL_EXT_SOURCES; ++i)
        if (ext->crossed[i] > level) level = ext->crossed[i];

    int32_t soc_max_mc = THERMAL_NONE;
    if (soc_usable) {
        const unsigned soc_groups[6] = {
            THERMAL_GROUP_CPU_D0, THERMAL_GROUP_CPU_D1, THERMAL_GROUP_CPU_D2,
            THERMAL_GROUP_CPUSS, THERMAL_GROUP_GPU, THERMAL_GROUP_OTHER
        };
        for (unsigned i = 0; i < 6; ++i) {
            const int32_t mc = groups[soc_groups[i]];
            if (mc != THERMAL_NONE && (soc_max_mc == THERMAL_NONE || mc > soc_max_mc)) soc_max_mc = mc;
        }
    }

    const int soc_crit = soc_max_mc != THERMAL_NONE && soc_max_mc >= THERMAL_LEVEL_SOC_CRIT_MC;
    const int batt_crit = batt_mc != THERMAL_NONE && batt_mc >= THERMAL_LEVEL_BATT_CRIT_MC;
    const int soc_safe = soc_max_mc == THERMAL_NONE || soc_max_mc < THERMAL_LEVEL_SOC_CRIT_RESUME_MC;
    const int batt_safe = batt_mc == THERMAL_NONE || batt_mc < THERMAL_LEVEL_BATT_CRIT_RESUME_MC;
    const uint64_t now_ns = in ? in->now_ns : 0ull;

    if (soc_crit || batt_crit) {
        if (!ext->crit_active) {
            ext->crit_active = 1u;
            ext->crit_since_ns = now_ns;
        } else if (now_ns >= ext->crit_since_ns && (now_ns - ext->crit_since_ns) >= THERMAL_LEVEL_CRIT_HOLD_NS) {
            ext->sleeping = 1u;
        }
    } else if (!ext->sleeping) {
        ext->crit_active = 0u;
        ext->crit_since_ns = 0ull;
    } else if (soc_safe && batt_safe) {
        ext->sleeping = 0u;
        ext->crit_active = 0u;
        ext->crit_since_ns = 0ull;
    }

    if (ext->sleeping && level < THERMAL_LEVEL_SLEEPING) level = THERMAL_LEVEL_SLEEPING;

    s->level = (uint8_t)level;
    if (level > s->highest) s->highest = (uint8_t)level;
    s->changes = prev_changes + (level != prev_level ? 1u : 0u);
    return level;
}

/* Fold MiCode pmk8550_xo_therm stateful tier (0=nominal, 1=78 C/8 C hyst -> Trapping, 2=80 C/10 C hyst -> Sleeping)
 * into fused thermal pressure so both CPU (CpuFreqProbe) and GPU (GpuPowerProbe/GpuDcvsPolicy) obey xo-therm. */
static inline unsigned thermal_level_apply_xo_tier(unsigned level, uint32_t xo_tier)
{
    if (xo_tier >= 2u && level < THERMAL_LEVEL_SLEEPING) return THERMAL_LEVEL_SLEEPING;
    if (xo_tier >= 1u && level < THERMAL_LEVEL_TRAPPING) return THERMAL_LEVEL_TRAPPING;
    return level;
}

static inline unsigned thermal_level_step_multi_xo(
    struct thermal_level_state *s,
    struct thermal_level_ext_state *ext,
    const int32_t groups[THERMAL_GROUPS],
    int sampled,
    uint32_t samples,
    const struct thermal_level_ext_input *in,
    uint32_t xo_tier)
{
    const uint8_t prev_level = s->level;
    const uint32_t prev_changes = s->changes;
    const unsigned base = thermal_level_step_multi(s, ext, groups, sampled, samples, in);
    const unsigned level = thermal_level_apply_xo_tier(base, xo_tier);
    s->level = (uint8_t)level;
    if (level > s->highest) s->highest = (uint8_t)level;
    s->changes = prev_changes + (level != prev_level ? 1u : 0u);
    return level;
}
#endif
