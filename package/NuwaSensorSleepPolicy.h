/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/*
 * Pure C11 sleep/resume state machine for nuwa SM8550 ADSP QSH sensors.
 *
 * Keeps non-wakeup sensors (accel/gyro/als/mag/rotv/magcal) stopped while the display is off
 * so IPCC SPI interrupts do not wake idle cores during standby. Proximity stays active during
 * screen-off ONLY when explicitly requested by iOS (DetectionMode != 0).
 */
#ifndef NUWA_SENSOR_SLEEP_POLICY_H
#define NUWA_SENSOR_SLEEP_POLICY_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum NuwaSnsChannel {
    NUWA_SNS_ACCEL = 0,
    NUWA_SNS_GYRO  = 1,
    NUWA_SNS_ALS   = 2,
    NUWA_SNS_PROX  = 3,
    NUWA_SNS_COUNT = 4
};

#define NUWA_SNS_DELIVERY_WAKEUP    0u
#define NUWA_SNS_DELIVERY_NO_WAKEUP 1u

#define NUWA_SNS_BIT(ch) (1u << (unsigned)(ch))
#define NUWA_SNS_ALL_MASK ((1u << NUWA_SNS_COUNT) - 1u)
#define NUWA_SNS_NON_WAKE_MASK \
    (NUWA_SNS_BIT(NUWA_SNS_ACCEL) | NUWA_SNS_BIT(NUWA_SNS_GYRO) | NUWA_SNS_BIT(NUWA_SNS_ALS))

typedef struct {
    int display_on;
    int q190_up;
    int prox_wanted;
    uint32_t found_mask;
    uint32_t active_mask;
    uint32_t ctrl_pending;
} NuwaSensorSleepState;

typedef struct {
    uint32_t enable_mask;
    uint32_t disable_mask;
    uint32_t desired_mask;
    uint8_t delivery[NUWA_SNS_COUNT];
} NuwaSensorSleepActions;

static inline void nuwa_sns_sleep_init(NuwaSensorSleepState *st, int display_on) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->display_on = display_on ? 1 : 0;
}

static inline void nuwa_sns_sleep_on_q190_reset(NuwaSensorSleepState *st) {
    if (!st) return;
    st->q190_up = 0;
    st->found_mask = 0u;
    st->active_mask = 0u;
    st->ctrl_pending = 0u;
}

static inline uint32_t nuwa_sns_sleep_desired_mask(const NuwaSensorSleepState *st) {
    if (!st || !st->q190_up) return 0u;
    uint32_t desired = 0u;
    if (st->display_on) {
        desired |= (st->found_mask & NUWA_SNS_NON_WAKE_MASK);
    }
    if (st->prox_wanted) {
        desired |= (st->found_mask & NUWA_SNS_BIT(NUWA_SNS_PROX));
    }
    return desired;
}

static inline void nuwa_sns_sleep_recompute(const NuwaSensorSleepState *st,
                                            NuwaSensorSleepActions *act) {
    if (!act) return;
    memset(act, 0, sizeof(*act));
    if (!st) return;

    act->delivery[NUWA_SNS_ACCEL] = NUWA_SNS_DELIVERY_NO_WAKEUP;
    act->delivery[NUWA_SNS_GYRO]  = NUWA_SNS_DELIVERY_NO_WAKEUP;
    act->delivery[NUWA_SNS_ALS]   = NUWA_SNS_DELIVERY_NO_WAKEUP;
    act->delivery[NUWA_SNS_PROX]  = NUWA_SNS_DELIVERY_WAKEUP;

    const uint32_t desired = nuwa_sns_sleep_desired_mask(st);
    const uint32_t active  = st->active_mask & NUWA_SNS_ALL_MASK;

    act->desired_mask = desired;
    act->enable_mask  = desired & ~active;
    act->disable_mask = active & ~desired;
}

static inline int nuwa_sns_sleep_is_busy(const NuwaSensorSleepState *st) {
    if (!st) return 0;
    if (st->ctrl_pending) return 1;
    if (!st->display_on) {
        return (st->active_mask & NUWA_SNS_ALL_MASK) != 0u;
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_SENSOR_SLEEP_POLICY_H */
