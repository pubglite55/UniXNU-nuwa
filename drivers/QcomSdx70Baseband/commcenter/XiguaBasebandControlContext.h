/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_CONTROL_CONTEXT_H
#define XIGUA_BASEBAND_CONTROL_CONTEXT_H

#include <stdint.h>

typedef struct {
    uint64_t epoch;
    uint64_t deadline_ms; /* 0 = unbounded session (no expiration) */
    unsigned admitted;
} XiguaBasebandControlContext;

#ifdef __cplusplus
extern "C" {
#endif

/* MPSS reports control admission independently of packet/WDA readiness. */
void xigua_baseband_control_context(uint64_t epoch, unsigned admitted, uint64_t deadline_ms);

#ifdef __cplusplus
}
#endif

/* 64-bit monotonic ms check: handles unbounded sessions (deadline_ms == 0) and
 * uptimes past UINT32_MAX ms (~49.7 days) without 32-bit truncation or overflow. */
static inline int xigua_baseband_control_context_ready(XiguaBasebandControlContext c, uint64_t now_ms)
{
    return c.epoch != 0 && c.admitted == 1u && (c.deadline_ms == 0 || now_ms < c.deadline_ms);
}

static inline int xigua_baseband_control_context_has_margin(XiguaBasebandControlContext c,
                                                            uint64_t now_ms, uint64_t margin_ms)
{
    if (!xigua_baseband_control_context_ready(c, now_ms)) return 0;
    if (c.deadline_ms == 0) return 1;
    return c.deadline_ms > now_ms && (c.deadline_ms - now_ms) > margin_ms;
}

static inline uint64_t xigua_baseband_control_context_deadline_ms(uint64_t now_ms, uint64_t duration_ms)
{
    if (!duration_ms) return 0;
    if (UINT64_MAX - now_ms < duration_ms) return UINT64_MAX;
    return now_ms + duration_ms;
}

#endif
