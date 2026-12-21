/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Fixed-size packet ring between the ADSP callback and the nuwa-sensors thread (NuwaSensorsProbe.cpp).
 * The IPCRTR GLINK channel offers 1024-byte intents, so a QRTR packet's payload fits in 1056 bytes.
 * Larger QMI jumbo reports (NSP_QMI_MAX_JUMBO=10240) are rejected explicitly (NSRING_OVERSIZED) and
 * counted as ring drops instead of being truncated into a malformed message. Portable C, no calls. */
#ifndef NUWA_SENSORS_RING_H
#define NUWA_SENSORS_RING_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { NSRING_SLOTS = 8u, NSRING_PACKET = 1056u };
enum { NSRING_OK = 0, NSRING_FULL = 1, NSRING_OVERSIZED = 2, NSRING_BAD = 3 };

typedef struct {
    uint32_t length;
    uint8_t data[NSRING_PACKET];
} NsringSlot;

typedef struct {
    NsringSlot slot[NSRING_SLOTS];
    uint32_t head, count;
} Nsring;

/* Copies one packet only when length is nonzero and <= NSRING_PACKET and a slot is free. Never truncates. */
static inline int nsring_push(Nsring *r, const uint8_t *data, uint32_t length)
{
    if (!r || !data || !length) return NSRING_BAD;
    if (length > NSRING_PACKET) return NSRING_OVERSIZED;
    if (r->count >= NSRING_SLOTS) return NSRING_FULL;
    NsringSlot *s = &r->slot[(r->head + r->count) % NSRING_SLOTS];
    s->length = length;
    for (uint32_t i = 0; i < length; ++i) s->data[i] = data[i];
    r->count++;
    return NSRING_OK;
}

/* Copies the oldest packet into out (capacity bytes). Returns NSRING_OK with the length, or NSRING_BAD. */
static inline int nsring_pop(Nsring *r, uint8_t *out, uint32_t capacity, uint32_t *length)
{
    if (!r || !out || !length || !r->count) return NSRING_BAD;
    NsringSlot *s = &r->slot[r->head % NSRING_SLOTS];
    if (s->length > capacity) return NSRING_BAD;
    *length = s->length;
    for (uint32_t i = 0; i < s->length; ++i) out[i] = s->data[i];
    r->head = (r->head + 1) % NSRING_SLOTS;
    r->count--;
    return NSRING_OK;
}

#ifdef __cplusplus
}
#endif
#endif
