/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Dual CS35L41 fault policy for the nuwa speaker path.
 *
 * EINT1 status bits (CS35L41 IRQ1_STATUS1, shared mask 0x800281c0):
 *   bit31 AMP_SHORT, bit17 TEMP_ERR, bit15 TEMP_WARN, bit8 BST_SHORT, bit7 BST_DCM_UVP, bit6 BST_OVP.
 * Hard faults (every error except TEMP_WARN) stop output immediately. TEMP_WARN steps the analog gain
 * down by 2 dB to an 8 dB floor; repeated warnings at the floor stop output as well. Clean polls restore
 * one gain step after eight consecutive clean health checks (1 s polling => 8 s hysteresis). */
#ifndef NUWA_CS35L41_H
#define NUWA_CS35L41_H
#include <stdint.h>
#include "ShengCs35l43.h"

#define NUWA_CS35L41_EINT1_ERROR_MASK 0x800281c0u
#define NUWA_CS35L41_EINT1_TEMP_WARN 0x00008000u
#define NUWA_CS35L41_EINT1_HARD_MASK (NUWA_CS35L41_EINT1_ERROR_MASK & ~NUWA_CS35L41_EINT1_TEMP_WARN)
#define NUWA_CS35L41_GAIN_MAX_DB CS35_GAIN_DB
#define NUWA_CS35L41_GAIN_STEP_DB 2u
#define NUWA_CS35L41_GAIN_FLOOR_DB 8u
#define NUWA_CS35L41_RECOVER_CLEAN_POLLS 8u

enum {
    NuwaAmpFaultNone = 0,
    NuwaAmpFaultStepDown = 1,
    NuwaAmpFaultStop = 2,
    NuwaAmpFaultRecover = 3
};

typedef struct {
    uint32_t gainDb, maxGainDb, minGainDb, cleanPolls, steps;
} NuwaAmpFaultState;

static inline void nuwa_amp_fault_init(NuwaAmpFaultState *s) {
    if (!s) return;
    s->gainDb = NUWA_CS35L41_GAIN_MAX_DB;
    s->maxGainDb = NUWA_CS35L41_GAIN_MAX_DB;
    s->minGainDb = NUWA_CS35L41_GAIN_FLOOR_DB;
    s->cleanPolls = 0;
    s->steps = 0;
}

/* status1 is the CS35L41 IRQ1_STATUS1 value read before the status program acknowledges it. */
static inline uint32_t nuwa_amp_fault_update(NuwaAmpFaultState *s, uint32_t status1) {
    if (!s) return NuwaAmpFaultNone;
    if (status1 & NUWA_CS35L41_EINT1_ERROR_MASK) {
        s->cleanPolls = 0;
        if (status1 & NUWA_CS35L41_EINT1_HARD_MASK) return NuwaAmpFaultStop;
        if (s->gainDb <= s->minGainDb) return NuwaAmpFaultStop;
        const uint32_t next = s->gainDb > s->minGainDb + NUWA_CS35L41_GAIN_STEP_DB
                                  ? s->gainDb - NUWA_CS35L41_GAIN_STEP_DB : s->minGainDb;
        if (next >= s->gainDb) return NuwaAmpFaultStop;
        s->gainDb = next;
        ++s->steps;
        return NuwaAmpFaultStepDown;
    }
    if (s->gainDb < s->maxGainDb) {
        if (++s->cleanPolls >= NUWA_CS35L41_RECOVER_CLEAN_POLLS) {
            s->cleanPolls = 0;
            uint32_t next = s->gainDb + NUWA_CS35L41_GAIN_STEP_DB;
            if (next > s->maxGainDb) next = s->maxGainDb;
            s->gainDb = next;
            if (next == s->maxGainDb) s->steps = 0;
            else if (s->steps) --s->steps;
            return NuwaAmpFaultRecover;
        }
    } else {
        s->cleanPolls = 0;
    }
    return NuwaAmpFaultNone;
}

/* One read-modify-write step for CS35_AMP_GAIN (bits 9:5, 0..20 dB). */
#ifdef __cplusplus
extern "C" {
#endif
unsigned cs35_gain_program(Cs35Step *out, unsigned gain_db);
#ifdef __cplusplus
}
#endif
#endif
