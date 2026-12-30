/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host-testable CS35L41 speaker route contract for nuwa.
 *
 * Default route (0) is the production dual-amplifier stereo path:
 *   0x40 bottom/B, I2S slot 1, 18 dB; 0x42 top/T, I2S slot 0, 18 dB;
 *   internal DSP bypassed, no fast-switch firmware required.
 *
 * Route 1 is a top-only (0x42/T) earpiece/handset scaffold. It is never
 * selected by default and cannot become active until an explicit opt-in and
 * a CS35L41 fast-switch firmware loader are both present: the vendor T amp
 * handset route uses T-handset.txt (384 B) and T AMP PCM Gain=5 with the
 * internal DSP, while the production kernel currently bypasses the DSP.
 * Amplifier analog gain for the scaffold is capped at 12 dB (below the 18 dB
 * speaker default) to avoid accidentally driving the earpiece at speaker level.
 */
#ifndef NUWA_AMP_ROUTE_H
#define NUWA_AMP_ROUTE_H
#include <stdint.h>
#include "NuwaCs35l41.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_AMP_ROUTE_STEREO 0u
#define NUWA_AMP_ROUTE_TOP_HANDSET 1u
#define NUWA_AMP_ROUTE_DEFAULT NUWA_AMP_ROUTE_STEREO
#define NUWA_AMP_ROUTE_MAX NUWA_AMP_ROUTE_TOP_HANDSET
#define NUWA_AMP_ROUTE_COUNT 2u
#define NUWA_AMP_INDEX_BOTTOM 0u
#define NUWA_AMP_INDEX_TOP 1u

#define NUWA_AMP_I2C_ADDR_BOTTOM 0x40u
#define NUWA_AMP_I2C_ADDR_TOP 0x42u
#define NUWA_AMP_RESET_GPIO_BOTTOM 183u
#define NUWA_AMP_RESET_GPIO_TOP 182u
#define NUWA_AMP_SLOT_BOTTOM 1u
#define NUWA_AMP_SLOT_TOP 0u
#define NUWA_AMP_GAIN_SPEAKER_DB NUWA_CS35L41_GAIN_MAX_DB
#define NUWA_AMP_GAIN_HANDSET_DB 12u
#define NUWA_AMP_GAIN_HANDSET_MAX_DB 12u
#define NUWA_AMP_HANDSET_FAST_SWITCH_FILE "T-handset.txt"
#define NUWA_AMP_HANDSET_PCM_GAIN 5u

typedef struct {
    unsigned route;
    uint32_t active_mask;        /* bit 0 bottom, bit 1 top */
    uint32_t power_up_mask;
    uint32_t power_down_mask;
    uint32_t slot[NUWA_AMP_ROUTE_COUNT];
    uint32_t gain_db[NUWA_AMP_ROUTE_COUNT];
    uint32_t gain_cap_db[NUWA_AMP_ROUTE_COUNT];
    const char *fast_switch_file;
    unsigned requires_dsp_firmware;
    unsigned handset_active;
} NuwaAmpRoutePlan;

/* Invalid routes fall back to the production stereo default. */
static inline int nuwa_amp_route_plan(unsigned route, NuwaAmpRoutePlan *out)
{
    if (!out) return 0;
    if (route > NUWA_AMP_ROUTE_MAX) route = NUWA_AMP_ROUTE_DEFAULT;
    out->route = route;
    out->slot[NUWA_AMP_INDEX_BOTTOM] = NUWA_AMP_SLOT_BOTTOM;
    out->slot[NUWA_AMP_INDEX_TOP] = NUWA_AMP_SLOT_TOP;
    out->handset_active = 0;
    if (route == NUWA_AMP_ROUTE_TOP_HANDSET) {
        out->active_mask = 1u << NUWA_AMP_INDEX_TOP;
        out->power_up_mask = 1u << NUWA_AMP_INDEX_TOP;
        out->power_down_mask = 1u << NUWA_AMP_INDEX_BOTTOM;
        out->gain_db[NUWA_AMP_INDEX_BOTTOM] = 0u;
        out->gain_db[NUWA_AMP_INDEX_TOP] = NUWA_AMP_GAIN_HANDSET_DB;
        out->gain_cap_db[NUWA_AMP_INDEX_BOTTOM] = NUWA_AMP_GAIN_SPEAKER_DB;
        out->gain_cap_db[NUWA_AMP_INDEX_TOP] = NUWA_AMP_GAIN_HANDSET_MAX_DB;
        out->fast_switch_file = NUWA_AMP_HANDSET_FAST_SWITCH_FILE;
        out->requires_dsp_firmware = 1u;
    } else {
        out->active_mask = (1u << NUWA_AMP_INDEX_BOTTOM) | (1u << NUWA_AMP_INDEX_TOP);
        out->power_up_mask = out->active_mask;
        out->power_down_mask = out->active_mask;
        out->gain_db[NUWA_AMP_INDEX_BOTTOM] = NUWA_AMP_GAIN_SPEAKER_DB;
        out->gain_db[NUWA_AMP_INDEX_TOP] = NUWA_AMP_GAIN_SPEAKER_DB;
        out->gain_cap_db[NUWA_AMP_INDEX_BOTTOM] = NUWA_AMP_GAIN_SPEAKER_DB;
        out->gain_cap_db[NUWA_AMP_INDEX_TOP] = NUWA_AMP_GAIN_SPEAKER_DB;
        out->fast_switch_file = 0;
        out->requires_dsp_firmware = 0u;
    }
    return 1;
}

/* Top-only handset route requires both explicit opt-in and fast-switch firmware. */
static inline int nuwa_amp_route_can_activate(const NuwaAmpRoutePlan *p, unsigned dsp_firmware_loaded,
                                               unsigned opt_in)
{
    if (!p) return 0;
    if (p->route == NUWA_AMP_ROUTE_STEREO) return 1;
    if (p->route != NUWA_AMP_ROUTE_TOP_HANDSET) return 0;
    return opt_in && dsp_firmware_loaded ? 1 : 0;
}

static inline int nuwa_amp_route_activate(NuwaAmpRoutePlan *p, unsigned dsp_firmware_loaded, unsigned opt_in)
{
    if (!p) return 0;
    const int ok = nuwa_amp_route_can_activate(p, dsp_firmware_loaded, opt_in);
    p->handset_active = (ok && p->route == NUWA_AMP_ROUTE_TOP_HANDSET) ? 1u : 0u;
    return ok;
}

/* Fills order[] with the amplifier indexes of mask in ascending order (production order). */
static inline unsigned nuwa_amp_route_power_order(const NuwaAmpRoutePlan *p, unsigned down,
                                                  unsigned order[NUWA_AMP_ROUTE_COUNT])
{
    if (!p || !order) return 0;
    const uint32_t mask = down ? p->power_down_mask : p->power_up_mask;
    unsigned n = 0;
    for (unsigned amp = 0; amp < NUWA_AMP_ROUTE_COUNT; ++amp) {
        if (mask & (1u << amp)) order[n++] = amp;
    }
    return n;
}

static inline unsigned nuwa_amp_route_clamp_gain(const NuwaAmpRoutePlan *p, unsigned amp, unsigned gain_db)
{
    if (!p || amp >= NUWA_AMP_ROUTE_COUNT) return 0;
    if (!(p->active_mask & (1u << amp))) return 0;
    if (gain_db > p->gain_cap_db[amp]) gain_db = p->gain_cap_db[amp];
    if (gain_db > 20u) gain_db = 20u;
    return gain_db;
}

/* Returns the CS35 program step count, or 0 when amp is not part of the route/mask. */
static inline unsigned nuwa_amp_route_power_program(const NuwaAmpRoutePlan *p, unsigned amp, unsigned down,
                                                    Cs35Step *steps)
{
    if (!p || !steps || amp >= NUWA_AMP_ROUTE_COUNT) return 0;
    const uint32_t mask = down ? p->power_down_mask : p->power_up_mask;
    if (!(mask & (1u << amp))) return 0;
    return down ? cs35_power_down_program(steps) : cs35_power_up_program(steps);
}

static inline unsigned nuwa_amp_route_gain_program(const NuwaAmpRoutePlan *p, unsigned amp, unsigned gain_db,
                                                   Cs35Step *steps)
{
    if (!p || !steps || amp >= NUWA_AMP_ROUTE_COUNT) return 0;
    const unsigned clamped = nuwa_amp_route_clamp_gain(p, amp, gain_db);
    if (!(p->active_mask & (1u << amp))) return 0;
    return cs35_gain_program(steps, clamped);
}

/* Fault state initialized with the route gain cap (12 dB top handset, 18 dB stereo). */
static inline void nuwa_amp_route_fault_init(const NuwaAmpRoutePlan *p, unsigned amp, NuwaAmpFaultState *s)
{
    if (!s) return;
    nuwa_amp_fault_init(s);
    if (!p || amp >= NUWA_AMP_ROUTE_COUNT) return;
    const uint32_t cap = p->gain_cap_db[amp];
    if (cap < s->maxGainDb) {
        s->maxGainDb = cap;
        if (s->gainDb > cap) s->gainDb = cap;
    }
}

#ifdef __cplusplus
}
#endif
#endif
