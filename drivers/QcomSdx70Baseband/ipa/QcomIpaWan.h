/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8550 IPA v5.5 WAN QMAPv5 framing, GSI ring layout, HOLB timer, and
 * dual-SIM mux split (mux 1..4 -> pdp_ip0..3; mux 5..6 -> DSDS IMS DCM bearers).
 */
#ifndef QCOM_IPA_WAN_H
#define QCOM_IPA_WAN_H

#include <stddef.h>
#include <stdint.h>
#include "QcomIpaV55.h"
#include "coachz_ipa_modem_proto.h"

#ifdef __cplusplus
#include "../ims/QcomModemWdsSession.h"
#endif

enum {
    MwTxCount = 8,
    MwRxCount = 16,
    MwTxBase = 0x10000,
    MwRxBase = 0x20000,
    MwTxStride = 2048,
    MwRxStride = 65536,
    MwRxBytes = 65535,
    MwGuard = 0xa5,
    MwRxFlags = (2 << 16) | (1 << 9),   /* gsi_trans.c gsi_tre_flags: a transfer, the last of its packet (IEOT) */
    MwArena = MwRxBase + MwRxCount * MwRxStride,
    MwIova = 0x20000000,
    MwMtu = 1500
};

#ifdef __cplusplus
static_assert(MwTxBase + MwTxCount * MwTxStride <= 0x14000 &&
              0x14000 + 0x4000 <= MwRxBase && MwArena <= 0x200000, "WAN layout");
#endif

struct MwRegister { unsigned offset, value; };

/* Official SM8550 dataipa (ipa_dp.c:5717-5728, ipahal_reg.c:680-697,
 * dump/ipa5.5/ipa_hwio.h:9649-9668): APPS_WAN_PROD (ep 2) sets ENDP_STATUS_n (+0x40 = 64;
 * RMSK=0x3ff, ATTR=0x3 RW, bits 31:10 RO=0) to STATUS_EN=1, STATUS_ENDP=22 (Q6_WAN_CONS),
 * STATUS_PKT_SUPPRESS=1 (0x22d) — exact readback 0x22d — so exception packets route to Q6
 * instead of unstarted ep 16 while normal filtered UL traffic suppresses status headers. */
static const struct MwRegister mwProducer[] = {
    {8,0},{12,0},{16,0x44},{20,1},{32,0},{36,0},{52,0},{56,0},{60,4},{64,QCOM_IPA_V55_WAN_TX_STATUS}
};
/* Official SM8550 dataipa [IPA_5_5][IPA_CLIENT_APPS_WAN_CONS] (ipa_utils.c:5308-5314,
 * 8310-8314, 8566-8579; ipahal_reg.c:2011-2065, 5176-5178; dump/ipa5.5/ipa_hwio.h:9820-9848)
 * assigns ep 24 (ch 1) to IPA_v5_5_GROUP_DL = 1 (ENDP_INIT_RSRC_GRP at +0x38 = 56) and
 * TX_SEL = IPA_TX_INSTANCE_DL = 1 (IPA_ENDP_INIT_PROD_CFG_n at +0x6c = 108; RMSK=0xfffffff7,
 * ATTR=0x3 RW, bit 3 reserved RO=0, all other bits RW -> exact readback 0x1). */
static const struct MwRegister mwConsumer[] = {
    {8,0},{16,0x2800c4},{20,0xb},{24,0xff000000},{36,0},{44,0},{56,1},{64,0},
    {QCOM_IPA_ENDP_INIT_PROD_CFG,QCOM_IPA_V55_TX_INSTANCE_DL}
};
/* AP WAN consumer uses generator 1 (1 ms) with 31 ms head-of-line timeout.
 * IPA v5.5 QTIME_TIMESTAMP_CFG (0x4ac): bits 7:0 are reserved RO=0 (DPL fields
 * removed in v5.5 per torvalds/linux ipa_main.c:371 & ipa_reg-v5.5.c:171);
 * TAG_TIMESTAMP_LSB=14 (bits 12:8), NAT_TIMESTAMP_LSB=24 (bits 20:16).
 * XO clock divider defaults to 192 - 1 = 191 (19.2 MHz / 192 = 100 kHz). */
#define MwTimestamp   ((14u << 8) | (24u << 16))
#define MwGranularity (3u | (4u << 3) | (5u << 6) | (5u << 9))
#define MwXoDivisor   191u
static const struct MwRegister mwHolb[] = {
    {0x2c, 0}, {0x30, (1u << 8) | 31u}, {0x2c, 1}, {0x2c, 1}
};

/* Compile-time register write counts matching mwOpen() -> mwProgram() so
 * MarbleWdsOwner.inc::marbleTransport() can never drift from mwProducer/mwConsumer/mwHolb. */
#define QCOM_IPA_WAN_BASE_REG_COUNT \
    ((unsigned)(sizeof(mwProducer) / sizeof(*mwProducer)) + \
     (unsigned)(sizeof(mwConsumer) / sizeof(*mwConsumer)))
#define QCOM_IPA_WAN_TIMERS_REG_COUNT \
    (QCOM_IPA_WAN_BASE_REG_COUNT + (unsigned)(sizeof(mwHolb) / sizeof(*mwHolb)))

static inline unsigned mwExpectedRegCount(int timers)
{
    return timers ? QCOM_IPA_WAN_TIMERS_REG_COUNT : QCOM_IPA_WAN_BASE_REG_COUNT;
}

static inline int mwTransportReady(const volatile uint32_t *wan, const volatile uint32_t *timers)
{
    if (!wan || !timers) return 0;
    return wan[1] == 5u && !wan[2] &&
           wan[3] == mwExpectedRegCount(timers[0] != 0u) &&
           (!timers[0] || (timers[7] && timers[11])) &&
           wan[7] == 2u && wan[8] == 2u;
}

static inline uint32_t mwDivider(uint32_t prior, int enable)
{
    const uint32_t div = (prior & 0x1ffu) ? (prior & 0x1ffu) : MwXoDivisor;
    return div | (enable ? (1u << 31) : 0u);
}

static inline unsigned mwOffset(int tx, uint64_t ordinal)
{
    return tx ? MwTxBase + MwTxStride * (unsigned)(ordinal % MwTxCount)
              : MwRxBase + MwRxStride * (unsigned)(ordinal % MwRxCount);
}

static inline unsigned mwRing(unsigned base, uint64_t ordinal)
{
    return base + 16u * (unsigned)(ordinal % 256u);
}

static inline int mwReady(const volatile uint32_t *v)
{
    return v && v[10] && !v[2] && !v[3] && !v[9] && v[12] == 0x1efu &&
           v[4] == 2u && v[5] == 5u && v[6] == 5u && v[7] == 1u && v[8] == v[17] &&
           v[13] == 2u && v[14] == 5u && v[15] == 5u && v[16] == 1u &&
           v[17] && v[17] <= MwRxBytes &&
           v[18] == 1u && v[19] >= MwMtu + 4u && v[19] <= MwTxStride;
}

static inline int mwCompletion(const struct QcomGsiRing *r, const uint32_t *ev, uint64_t next)
{
    return r && ev && ev[0] == mwRing(r->transfer[2], next) && !ev[1] &&
           (ev[2] >> 24) == 2u && (ev[3] >> 24) == r->channel &&
           (r->tx || (ev[2] & 0xffffu));
}

static inline unsigned qm_ip_packet_family(const uint8_t *ip, size_t n)
{
    if (!ip || n < 20u || n > MwMtu) return 0;
    const unsigned v = ip[0] >> 4;
    if (v == 4u && (ip[0] & 15u) >= 5u && (size_t)(ip[0] & 15u) * 4u <= n &&
        (((size_t)ip[2] << 8) | ip[3]) == n)
        return 4u;
    if (v == 6u && n >= 40u && ((((size_t)ip[4] << 8) | ip[5]) + 40u) == n)
        return 6u;
    return 0;
}

struct QmQmapFrame {
    unsigned command, mux;
    const uint8_t *data;
    size_t bytes;
    unsigned family;
};

enum { QmQmapDone = 1 };

static inline int qm_qmap_next(const uint8_t *p, size_t n, size_t *off, struct QmQmapFrame *f)
{
    if (!p || !off || !f || n > MwRxBytes || *off > n) return -1;
    if (*off == n) return QmQmapDone;
    const uint8_t *q = p + *off;
    const struct cim_packet pkt = cim_ingress_next(q, (uint32_t)(n - *off), 0);
    if (!pkt.consumed || (q[0] & 0x40u) || !pkt.ip_len) return -1;
    const uint8_t *ip = q + pkt.ip_offset;
    const unsigned family = qm_ip_packet_family(ip, pkt.ip_len);
    if (!pkt.command && !family) return -1;
    f->command = (unsigned)pkt.command;
    f->mux = pkt.mux_id;
    f->data = ip;
    f->bytes = pkt.ip_len;
    f->family = family;
    *off += pkt.consumed;
    return 0;
}

static inline size_t qm_qmap_encode(uint8_t mux, const uint8_t *ip, size_t n, uint8_t *p, size_t cap)
{
    if (!mux || mux > 4u || !p || !qm_ip_packet_family(ip, n) || cap > MwRxBytes) return 0;
    return cim_egress(p, (uint32_t)cap, ip, (uint32_t)n, mux, 0);
}

#ifdef __cplusplus
/* Dual-SIM dedicated IMS bearer classifier (mux 5 = SIM 1 / slot 0, mux 6 = SIM 2 / slot 1).
 * MPSS owns IMS PDNs; ordinary pdp_ip0..3 must never receive mux 5 or mux 6 frames. */
template<class Pdp>
static inline bool qcom_wan_dedicated_ims(const QmQmapFrame &f, const Pdp &p,
                                          uint64_t wanEpoch, uint64_t imsEpoch,
                                          unsigned local, unsigned node, unsigned port)
{
    const auto &s = p.wds;
    const auto &net = s.settings;
    const unsigned expected_mux = 5u + p.slot_index;
    const unsigned expected_sub = 1u + p.slot_index;
    if (p.slot_index > 1u || f.mux != expected_mux || f.command || !f.data)
        return false;
    if (f.family != p.ip_family || (f.family != 4u && f.family != 6u))
        return false;
    if (qm_ip_packet_family(f.data, f.bytes) != f.family)
        return false;
    const unsigned needed = QmWdsIpFamily | (f.family == 6u ? QmWdsV6Address : QmWdsV4Address) | QmWdsMtu;
    return f.bytes <= net.mtu && net.mtu >= 1280u && net.mtu <= MwMtu &&
           wanEpoch && wanEpoch == imsEpoch && imsEpoch == s.epoch &&
           p.accepted && p.indicated && !p.failure && !p.closing && !p.completed &&
           p.requester_node == node && local && port &&
           s.local == local && s.node == node && s.port == port &&
           s.config.mux_id == expected_mux && s.config.subscription == expected_sub &&
           s.bound == expected_sub && s.config.ip_family == f.family &&
           s.config.endpoint_type == 4u && s.config.interface_number == 1u &&
           s.phase == QmWdsSessionActive && s.ready && s.started &&
           s.handle && s.handle != UINT32_MAX && s.connection == 2u &&
           !s.result && !s.failed && !s.uncertain && !s.pending &&
           !s.stop_attempted && !s.stopped &&
           net.family == f.family && (net.present & needed) == needed;
}
#endif

#endif /* QCOM_IPA_WAN_H */
