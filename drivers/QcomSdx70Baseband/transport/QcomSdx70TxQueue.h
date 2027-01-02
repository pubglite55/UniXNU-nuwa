/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Non-head-of-line-blocking, per-destination flow-aware QRTR TX queue scheduler
 * for SM8550 (SDX70) GLINK IPCRTR. Pure C11/C++17 header shared between
 * QcomSdx70Mpss.cpp and the host ASan/UBSan test suite.
 */
#ifndef QCOM_SDX70_TX_QUEUE_H
#define QCOM_SDX70_TX_QUEUE_H

#include <stdint.h>
#include <string.h>

#include "QcomGlink.h"
#include "QcomQrtr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Maximum queued DATA packets per single (dst_node, dst_port) destination
 * (1/8 of the 64-slot TX queue). Prevents any single flow-blocked peer port
 * from exhausting all 64 slots and starving DMS/UIM/NAS/WDS/IPA/DEL_CLIENT.
 * Control packets (type != QRTR_TYPE_DATA, including DEL_CLIENT) are never capped. */
#define QCOM_SDX70_TX_PER_DEST_MAX 8u

/* Maximum QRTR payload that fits inside QRTR_MAX_PACKET (17408 B) after the
 * 32-byte qrtr_hdr_v1 header. */
#define QCOM_SDX70_TX_PAYLOAD_MAX (QRTR_MAX_PACKET - QRTR_HDR_LEN)

enum {
    QCOM_SDX70_TXQ_OK = 0,
    QCOM_SDX70_TXQ_EMSGSIZE = -1,
    QCOM_SDX70_TXQ_FULL = -2,
    QCOM_SDX70_TXQ_DEST_FULL = -3,
};

typedef struct {
    uint64_t seq;
    uint32_t type;
    uint32_t local;
    uint32_t node;
    uint32_t port;
    uint32_t len;
    uint8_t  data[QCOM_SDX70_IPCRTR_INTENT_SIZE];
} QcomSdx70TxEntry;

typedef struct {
    uint32_t node;
    uint32_t port;
} QcomSdx70TxDest;

typedef struct {
    QcomSdx70TxEntry *pool;
    uint8_t           order[QCOM_SDX70_TX_QUEUE_SLOTS];
    uint64_t          used_mask;
    uint32_t          count;
    uint64_t          next_seq;
} QcomSdx70TxQueue;

static inline void qcom_sdx70_txq_init(QcomSdx70TxQueue *q, QcomSdx70TxEntry *pool)
{
    if (!q) return;
    memset(q, 0, sizeof(*q));
    q->pool = pool;
    q->next_seq = 1ull;
}

static inline uint32_t qcom_sdx70_txq_drain(QcomSdx70TxQueue *q)
{
    if (!q) return 0u;
    const uint32_t drained = q->count;
    q->count = 0u;
    q->used_mask = 0ull;
    return drained;
}

static inline uint32_t qcom_sdx70_txq_dest_count(const QcomSdx70TxQueue *q,
                                                 uint32_t node, uint32_t port)
{
    if (!q || !q->pool) return 0u;
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < q->count; i++) {
        const QcomSdx70TxEntry *e = &q->pool[q->order[i]];
        if (e->type == QRTR_TYPE_DATA && e->node == node && e->port == port) n++;
    }
    return n;
}

static inline int qcom_sdx70_txq_enqueue(QcomSdx70TxQueue *q,
                                         uint32_t type, uint32_t local,
                                         uint32_t node, uint32_t port,
                                         const uint8_t *body, uint32_t len)
{
    if (!q || !q->pool || len > QCOM_SDX70_TX_PAYLOAD_MAX || (len && !body))
        return QCOM_SDX70_TXQ_EMSGSIZE;
    if (q->count >= QCOM_SDX70_TX_QUEUE_SLOTS)
        return QCOM_SDX70_TXQ_FULL;
    if (type == QRTR_TYPE_DATA && port != QRTR_PORT_CTRL &&
        qcom_sdx70_txq_dest_count(q, node, port) >= QCOM_SDX70_TX_PER_DEST_MAX)
        return QCOM_SDX70_TXQ_DEST_FULL;
    const uint64_t free_bits = ~q->used_mask;
    if (!free_bits) return QCOM_SDX70_TXQ_FULL;
    const unsigned slot = (unsigned)__builtin_ctzll(free_bits);
    if (slot >= QCOM_SDX70_TX_QUEUE_SLOTS) return QCOM_SDX70_TXQ_FULL;

    q->used_mask |= (1ull << slot);
    QcomSdx70TxEntry *e = &q->pool[slot];
    if (!q->next_seq) q->next_seq = 1ull;
    e->seq = q->next_seq++;
    e->type = type;
    e->local = local;
    e->node = node;
    e->port = port;
    e->len = len;
    if (len && body) memcpy(e->data, body, len);
    q->order[q->count++] = (uint8_t)slot;
    return QCOM_SDX70_TXQ_OK;
}

static inline int qcom_sdx70_txq_dest_in_list(const QcomSdx70TxDest *list, uint32_t count,
                                              uint32_t node, uint32_t port)
{
    if (!list) return 0;
    for (uint32_t i = 0u; i < count; i++) {
        if (list[i].node == node && list[i].port == port) return 1;
    }
    return 0;
}

static inline void qcom_sdx70_txq_dest_add(QcomSdx70TxDest *list, uint32_t *count, uint32_t cap,
                                           uint32_t node, uint32_t port)
{
    if (!list || !count || *count >= cap) return;
    if (qcom_sdx70_txq_dest_in_list(list, *count, node, port)) return;
    list[*count].node = node;
    list[*count].port = port;
    (*count)++;
}

/* Pick the first runnable queued entry in FIFO order per destination.
 * Control packets (type != QRTR_TYPE_DATA, including DEL_CLIENT) are always runnable.
 * DATA packets whose (node, port) is flow-blocked or already skipped in this flush pass
 * are skipped without blocking other destinations, while preserving strict FIFO order
 * among all packets sharing the same (node, port). */
static inline int qcom_sdx70_txq_pick_runnable(const QcomSdx70TxQueue *q,
                                               const struct qrtr_state *qrtr,
                                               QcomSdx70TxDest *skipped,
                                               uint32_t *skipped_count,
                                               uint32_t skipped_cap,
                                               uint32_t *out_pos,
                                               QcomSdx70TxEntry *out_copy)
{
    if (!q || !q->pool || !out_copy) return 0;
    for (uint32_t i = 0u; i < q->count; i++) {
        const QcomSdx70TxEntry *e = &q->pool[q->order[i]];
        if (e->type == QRTR_TYPE_DATA) {
            if (skipped && skipped_count &&
                qcom_sdx70_txq_dest_in_list(skipped, *skipped_count, e->node, e->port))
                continue;
            if (qrtr && qrtr_flow_blocked(qrtr, e->node, e->port)) {
                if (skipped && skipped_count)
                    qcom_sdx70_txq_dest_add(skipped, skipped_count, skipped_cap, e->node, e->port);
                continue;
            }
        }
        out_copy->seq = e->seq;
        out_copy->type = e->type;
        out_copy->local = e->local;
        out_copy->node = e->node;
        out_copy->port = e->port;
        out_copy->len = e->len;
        if (e->len) memcpy(out_copy->data, e->data, e->len);
        if (out_pos) *out_pos = i;
        return 1;
    }
    return 0;
}

/* Remove the entry with sequence `seq` (using `hint_pos` as O(1) fast path),
 * compacting only the 64-byte order array (never copying 17.4 KiB payloads). */
static inline int qcom_sdx70_txq_remove_seq(QcomSdx70TxQueue *q, uint32_t hint_pos, uint64_t seq)
{
    if (!q || !q->pool || !q->count) return 0;
    uint32_t pos = q->count;
    if (hint_pos < q->count && q->pool[q->order[hint_pos]].seq == seq) {
        pos = hint_pos;
    } else {
        for (uint32_t i = 0u; i < q->count; i++) {
            if (q->pool[q->order[i]].seq == seq) {
                pos = i;
                break;
            }
        }
    }
    if (pos >= q->count) return 0;
    const unsigned slot = q->order[pos];
    if (pos + 1u < q->count) {
        memmove(&q->order[pos], &q->order[pos + 1u],
                (size_t)(q->count - 1u - pos) * sizeof(q->order[0]));
    }
    q->count--;
    q->used_mask &= ~(1ull << slot);
    return 1;
}

/* Count queued entries that can currently transmit (all non-DATA control packets plus
 * DATA packets targeting non-flow-blocked destinations). Returns 0 when every queued
 * entry is waiting on peer RESUME_TX so the worker can sleep cleanly without spinning. */
static inline uint32_t qcom_sdx70_txq_runnable_count(const QcomSdx70TxQueue *q,
                                                     const struct qrtr_state *qrtr)
{
    if (!q || !q->pool) return 0u;
    uint32_t runnable = 0u;
    for (uint32_t i = 0u; i < q->count; i++) {
        const QcomSdx70TxEntry *e = &q->pool[q->order[i]];
        if (e->type != QRTR_TYPE_DATA || !qrtr || !qrtr_flow_blocked(qrtr, e->node, e->port))
            runnable++;
    }
    return runnable;
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_SDX70_TX_QUEUE_H */
