/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Fixed-size packet ring between the ADSP callback and the nuwa-sensors thread (NuwaSensorsProbe.cpp).
 * The IPCRTR GLINK channel offers 2048-byte intents, so one QRTR packet fits in 2048 bytes. Each slot also
 * records the local client connection (0 = lookup, 1 + sensor kind). Larger QMI jumbo reports
 * (NSP_QMI_MAX_JUMBO=10240) are rejected explicitly (NSRING_OVERSIZED) and counted as ring drops instead of
 * being truncated into a malformed message. The object is about 128 KiB; allocate it, do not put it in BSS.
 * Portable C, no calls. */
#ifndef NUWA_SENSORS_RING_H
#define NUWA_SENSORS_RING_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { NSRING_SLOTS = 64u, NSRING_PACKET = 2048u };
enum { NSRING_OK = 0, NSRING_FULL = 1, NSRING_OVERSIZED = 2, NSRING_BAD = 3 };

typedef struct {
    uint32_t length;
    uint32_t conn;
    uint8_t data[NSRING_PACKET];
} NsringSlot;

typedef struct {
    NsringSlot slot[NSRING_SLOTS];
    uint32_t head, count;
} Nsring;

/* Copies one packet only when length is nonzero and <= NSRING_PACKET and a slot is free. Never truncates. */
static inline int nsring_push_conn(Nsring *r, uint32_t conn, const uint8_t *data, uint32_t length)
{
    if (!r || !data || !length) return NSRING_BAD;
    if (length > NSRING_PACKET) return NSRING_OVERSIZED;
    if (r->count >= NSRING_SLOTS) return NSRING_FULL;
    NsringSlot *s = &r->slot[(r->head + r->count) % NSRING_SLOTS];
    s->length = length;
    s->conn = conn;
    for (uint32_t i = 0; i < length; ++i) s->data[i] = data[i];
    r->count++;
    return NSRING_OK;
}

static inline int nsring_push(Nsring *r, const uint8_t *data, uint32_t length)
{
    return nsring_push_conn(r, 0, data, length);
}

/* Copies the oldest packet into out (capacity bytes). Returns NSRING_OK with the length, or NSRING_BAD.
 * conn may be null. */
static inline int nsring_pop_conn(Nsring *r, uint8_t *out, uint32_t capacity, uint32_t *length, uint32_t *conn)
{
    if (!r || !out || !length || !r->count) return NSRING_BAD;
    NsringSlot *s = &r->slot[r->head % NSRING_SLOTS];
    if (s->length > capacity) return NSRING_BAD;
    *length = s->length;
    if (conn) *conn = s->conn;
    for (uint32_t i = 0; i < s->length; ++i) out[i] = s->data[i];
    r->head = (r->head + 1) % NSRING_SLOTS;
    r->count--;
    return NSRING_OK;
}

static inline int nsring_pop(Nsring *r, uint8_t *out, uint32_t capacity, uint32_t *length)
{
    return nsring_pop_conn(r, out, capacity, length, 0);
}

#ifdef __cplusplus
}
#endif
#endif
