/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_POWER_WAKE_H
#define XIGUA_BASEBAND_POWER_WAKE_H
#include <stdint.h>
#include <stddef.h>
/* A fixed RF-disabled control wake. This API cannot request Online0. */
static inline size_t xigua_baseband_low_power_request(uint16_t transaction, uint8_t *out, size_t capacity)
{
    if (!transaction || !out || capacity < 11) return 0;
    const uint8_t request[11] = {0,(uint8_t)transaction,(uint8_t)(transaction >> 8),0x2e,0,4,0,1,1,0,1};
    for (unsigned i = 0; i < sizeof request; ++i) out[i] = request[i];
    return sizeof request;
}
#endif
