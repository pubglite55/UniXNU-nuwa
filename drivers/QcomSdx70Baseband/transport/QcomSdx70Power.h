/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8550 (SDX70) MPSS PIL proxy-vote handover state machine and interrupt-driven
 * worker wake/timeout policy. Pure C11/C++17 header shared between QcomSdx70Mpss.cpp
 * and the host ASan/UBSan test suite.
 */
#ifndef QCOM_SDX70_POWER_H
#define QCOM_SDX70_POWER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MPSS SMP2P "slave-kernel" inbound status bits (matches Linux qcom_q6v5.c). */
#define QCOM_SDX70_SMP2P_FATAL        (1u << 0)
#define QCOM_SDX70_SMP2P_READY        (1u << 1)
#define QCOM_SDX70_SMP2P_HANDOVER     (1u << 2)
#define QCOM_SDX70_SMP2P_STOP_ACK     (1u << 3)

/* Latched MPSS slave-state bit set on SMP2P_FATAL (mirrors QcomSdx70Mpss.cpp kFatal). */
#define QCOM_SDX70_SLAVE_FATAL        (1u << 31)

/* Interrupt-driven MPSS worker idle fallback timeouts (milliseconds). */
#define QCOM_SDX70_WAIT_ACTIVE_MS     2u   /* GLINK bring-up or active WAN TX/RX burst */
#define QCOM_SDX70_WAIT_PENDING_MS    5u   /* awaiting handover, TX backpressure, or IPA init */
#define QCOM_SDX70_WAIT_WAN_IDLE_MS   20u  /* WAN GSI rings open & published, between bursts */
#define QCOM_SDX70_WAIT_STEADY_MS     100u /* booted, proxy votes released, quiescent steady state */
#define QCOM_SDX70_WAN_BURST_HOLD_MS  200u /* stay in 2 ms burst mode after WAN TX/RX activity */

enum {
    QCOM_SDX70_PROXY_NONE = 0,
    QCOM_SDX70_PROXY_RELEASE_HANDOVER = 1,
    QCOM_SDX70_PROXY_RELEASE_FATAL = 2,
};

typedef struct {
    uint32_t cx_addr;
    uint32_t cx_level;
    uint32_t mss_addr;
    uint32_t mss_level;
    uint8_t  configured;
    uint8_t  held;
    uint8_t  handed_over;
    uint8_t  reserved;
    uint32_t assert_count;
    uint32_t release_count;
} QcomSdx70ProxyVotes;

static inline int qcom_sdx70_proxy_configure(QcomSdx70ProxyVotes *s,
                                             uint32_t cx_addr, uint32_t cx_level,
                                             uint32_t mss_addr, uint32_t mss_level)
{
    if (!s || !cx_addr) return 0;
    s->cx_addr = cx_addr;
    s->cx_level = cx_level;
    s->mss_addr = mss_addr;
    s->mss_level = mss_addr ? mss_level : 0u;
    s->configured = 1u;
    return 1;
}

static inline int qcom_sdx70_proxy_prepare_assert(const QcomSdx70ProxyVotes *s,
                                                  uint32_t addrs[2],
                                                  uint32_t vals[2],
                                                  unsigned *out_count)
{
    if (!s || !s->configured || !s->cx_addr || !addrs || !vals || !out_count)
        return 0;
    addrs[0] = s->cx_addr;
    vals[0] = s->cx_level;
    unsigned count = 1u;
    if (s->mss_addr) {
        addrs[1] = s->mss_addr;
        vals[1] = s->mss_level;
        count = 2u;
    } else {
        addrs[1] = 0u;
        vals[1] = 0u;
    }
    *out_count = count;
    return 1;
}

static inline void qcom_sdx70_proxy_commit_assert(QcomSdx70ProxyVotes *s)
{
    if (!s || !s->configured) return;
    s->held = 1u;
    s->handed_over = 0u;
    s->assert_count++;
}

static inline unsigned qcom_sdx70_proxy_smp2p_action(const QcomSdx70ProxyVotes *s,
                                                     uint32_t smp2p_val)
{
    if (!s || !s->configured || !s->held) return QCOM_SDX70_PROXY_NONE;
    if (smp2p_val & QCOM_SDX70_SMP2P_FATAL)
        return QCOM_SDX70_PROXY_RELEASE_FATAL;
    if ((smp2p_val & QCOM_SDX70_SMP2P_HANDOVER) && !s->handed_over)
        return QCOM_SDX70_PROXY_RELEASE_HANDOVER;
    return QCOM_SDX70_PROXY_NONE;
}

static inline int qcom_sdx70_proxy_prepare_release(const QcomSdx70ProxyVotes *s,
                                                   uint32_t addrs[2],
                                                   uint32_t vals[2],
                                                   unsigned *out_count)
{
    if (!s || !s->configured || !s->held || !s->cx_addr || !addrs || !vals || !out_count)
        return 0;
    addrs[0] = s->cx_addr;
    vals[0] = 0u;
    unsigned count = 1u;
    if (s->mss_addr) {
        addrs[1] = s->mss_addr;
        vals[1] = 0u;
        count = 2u;
    } else {
        addrs[1] = 0u;
        vals[1] = 0u;
    }
    *out_count = count;
    return 1;
}

static inline void qcom_sdx70_proxy_commit_release(QcomSdx70ProxyVotes *s, int is_handover)
{
    if (!s || !s->held) return;
    s->held = 0u;
    if (is_handover) s->handed_over = 1u;
    s->release_count++;
}

/* TX queue admission & drain policy: refuse new TX while MPSS is fatal and drain
 * queued TX packets whenever MPSS is fatal or GLINK is down/broken so a stale
 * gTxCount can never lock the worker into a 5 ms (200 Hz) retry spin. */
static inline int qcom_sdx70_tx_can_accept(uint32_t slave_flags)
{
    return (slave_flags & QCOM_SDX70_SLAVE_FATAL) == 0u ? 1 : 0;
}

static inline int qcom_sdx70_tx_should_drain(uint32_t slave_flags,
                                             uint8_t glink_up,
                                             uint8_t glink_broken)
{
    return ((slave_flags & QCOM_SDX70_SLAVE_FATAL) != 0u ||
            !glink_up ||
            glink_broken != 0u) ? 1 : 0;
}

typedef struct {
    uint8_t glink_up;
    uint8_t proxy_votes_held;
    uint8_t tx_pending;
    uint8_t ipa_boot_pending;
    uint8_t sim_fast_scan;
    uint8_t wan_open;
    uint8_t wan_tx_inflight;
    uint8_t wan_burst_active;
    uint8_t mpss_fatal;
} QcomSdx70WorkerState;

static inline uint8_t qcom_sdx70_wan_burst_active(uint64_t now_ms, uint64_t last_activity_ms)
{
    if (!last_activity_ms || now_ms < last_activity_ms) return 0u;
    return (now_ms - last_activity_ms) < QCOM_SDX70_WAN_BURST_HOLD_MS ? 1u : 0u;
}

static inline uint32_t qcom_sdx70_worker_timeout_ms(const QcomSdx70WorkerState *st)
{
    if (!st) return QCOM_SDX70_WAIT_ACTIVE_MS;
    if (st->mpss_fatal)
        return QCOM_SDX70_WAIT_STEADY_MS;
    if (!st->glink_up || st->wan_tx_inflight || st->wan_burst_active)
        return QCOM_SDX70_WAIT_ACTIVE_MS;
    if (st->proxy_votes_held || st->tx_pending || st->ipa_boot_pending)
        return QCOM_SDX70_WAIT_PENDING_MS;
    if (st->wan_open || st->sim_fast_scan)
        return QCOM_SDX70_WAIT_WAN_IDLE_MS;
    return QCOM_SDX70_WAIT_STEADY_MS;
}

typedef struct {
    void *context;
    int (*assert_wait)(void *ctx, uint32_t timeout_ms);
    void (*clear_wait)(void *ctx);
    int (*block)(void *ctx);
} QcomSdx70WaitOps;

/* Race-free check -> assert_wait -> atomic re-check -> clear_wait / block.
 * Returns 1 if woken by a wake bit or event, 0 if timed out. */
static inline int qcom_sdx70_wait_for_wake(volatile uint32_t *wake_flags,
                                           uint32_t timeout_ms,
                                           const QcomSdx70WaitOps *ops,
                                           uint32_t *out_flags)
{
    if (!wake_flags) {
        if (out_flags) *out_flags = 0u;
        return 0;
    }
    uint32_t bits = __atomic_load_n(wake_flags, __ATOMIC_SEQ_CST);
    if (bits) {
        if (out_flags) *out_flags = bits;
        return 1;
    }
    if (!timeout_ms || !ops || !ops->assert_wait || !ops->clear_wait || !ops->block) {
        if (out_flags) *out_flags = 0u;
        return 0;
    }
    if (!ops->assert_wait(ops->context, timeout_ms)) {
        bits = __atomic_load_n(wake_flags, __ATOMIC_SEQ_CST);
        if (out_flags) *out_flags = bits;
        return 1;
    }
    /* Re-check wake_flags AFTER registering on the waitq to close the wake race. */
    bits = __atomic_load_n(wake_flags, __ATOMIC_SEQ_CST);
    if (bits) {
        ops->clear_wait(ops->context);
        if (out_flags) *out_flags = bits;
        return 1;
    }
    const int woken = ops->block(ops->context);
    bits = __atomic_load_n(wake_flags, __ATOMIC_SEQ_CST);
    if (out_flags) *out_flags = bits;
    return (bits != 0u || woken != 0) ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_SDX70_POWER_H */
