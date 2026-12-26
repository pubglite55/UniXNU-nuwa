/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The existing MPSS worker and bb_lock own this read-only DMS client. */
#include "QcomModem.h"
#include "XiguaBasebandBootState.h"
namespace {
bool bb_native_power_blocks_bootstate();
constexpr uint32_t kNativeBootQueryInterval = 5000, kNativeBootQueryTimeout = 3000;
constexpr uint32_t kNativeBootFreshness = 10000;
constexpr unsigned kNativeBootQueryLimit = 128;
struct NativeBootState {
    uint64_t epoch = 0;
    uint32_t node = 0, port = 0, version = 0, instance = 0;
    uint32_t next_query = 0, deadline = 0, fresh_until = 0;
    uint16_t transaction = 0x8780;
    int slot = -1;
    unsigned queries = 0;
    uint8_t mode = 0xff;
    bool pending = false, known = false, alive_pending = false;
};
NativeBootState bb_native_boot;
uint64_t bb_native_boot_seen_epoch = 0;
bool bb_native_boot_ready_seen = false;
unsigned bb_native_boot_power_gated = 0u;

bool bb_native_boot_powered()
{
    return bb_control.powered != 0 || bb_native_boot_power_gated == 0u;
}

bool bb_native_boot_peer_current(const cbq_server *peer)
{
    return peer && peer->version == 1 && peer->version == bb_native_boot.version &&
        peer->instance == bb_native_boot.instance && peer->node == bb_native_boot.node &&
        peer->port == bb_native_boot.port;
}

bool bb_native_boot_client_current()
{
    const int slot = bb_native_boot.slot;
    return slot >= 0 && unsigned(slot) < bb_qmux.modem_slots &&
        bb_qmux.client[slot].used && bb_qmux.client[slot].service == 2 &&
        bb_qmux.client[slot].channel == CBQ_INTERNAL;
}

unsigned bb_native_boot_stage(uint32_t now)
{
    const auto &state = bb_native_boot;
    const auto *peer = cbq_server_find(&bb_qmux, 2);
    const bool ready = xigua_baseband_control_context_ready(bb_native_control, bb_now_ms64()) &&
        bb_native_boot_powered() && !bb_abp_reset.pending && !bb_native_power_blocks_bootstate() && bb_native_boot_client_current() && bb_native_boot_peer_current(peer);
    return xigua_baseband_firmware_bootstage(ready, bb_native_control.epoch,
        state.epoch, now, state.fresh_until, state.known, state.mode);
}

void bb_native_boot_publish(uint32_t now)
{
    const unsigned stage = bb_native_boot_stage(now), before = bb_pci_bootstage;
    bb_xigua_publish_bootstage(stage);
    if (stage == 3 && before != 3 && bb_pci_bootstage == 3)
        bb_native_boot.alive_pending = true;
}

void bb_native_boot_retire()
{
    auto &state = bb_native_boot;
    if (state.slot >= 0) cbq_client_free(&bb_qmux, unsigned(state.slot));
    state = {};
    bb_xigua_publish_bootstage(0);
}

void bb_native_boot_mode_event(unsigned mode)
{
    if (mode != 4 && mode != 5 && mode != 0xff) return;
    // Supersede any older GET on this port; the next query advances its
    // transaction before an old successful reply can be accepted again.
    auto &state = bb_native_boot;
    state.pending = state.known = state.alive_pending = false;
    state.deadline = state.fresh_until = 0;
    state.next_query = bb_now_ms();
    bb_xigua_publish_bootstage(0);
}

void bb_native_boot_context_updated(uint64_t now)
{
    if (bb_native_boot_seen_epoch != bb_native_control.epoch) {
        bb_native_boot_seen_epoch = bb_native_control.epoch;
        bb_native_boot_ready_seen = false;
        bb_native_boot_power_gated = 0u;
    }
    if (!xigua_baseband_control_context_ready(bb_native_control, now) || !bb_native_boot_powered() ||
        (bb_native_boot.slot >= 0 && bb_native_boot.epoch != bb_native_control.epoch))
        bb_native_boot_retire();
}

bool bb_native_boot_reply(const cbq_result &r, uint32_t node, uint32_t port,
                          const uint8_t *sdu, unsigned size)
{
    auto &state = bb_native_boot;
    if (state.slot < 0 || r.kind != CBQ_TO_HOST || r.service != 2 || r.channel != CBQ_INTERNAL ||
        r.local_port != CBQ_PORT_BASE + unsigned(state.slot)) return false;
    const uint32_t now = bb_now_ms();
    const uint64_t now64 = bb_now_ms64();
    const auto *peer = cbq_server_find(&bb_qmux, 2);
    if (!xigua_baseband_control_context_ready(bb_native_control, now64) ||
        state.epoch != bb_native_control.epoch || !bb_native_boot_client_current() || !bb_native_boot_peer_current(peer)) {
        bb_native_boot_retire();
        return true;
    }
    if (!state.pending || now >= state.deadline || node != state.node || port != state.port)
        return true;
    QmStatus mode = {};
    const int result = qm_response(QmDmsMode, state.transaction, sdu, size, &mode);
    if (result == QmUnrelated) return true;
    state.pending = false;
    if (result == QmOk) {
        state.mode = mode.operating_mode;
        state.known = state.mode <= 7;
        if (state.known && (state.mode <= 3 || state.mode == 6 || state.mode == 7))
            bb_native_boot_ready_seen = true;
        state.fresh_until = state.known && now <= UINT32_MAX - kNativeBootFreshness ?
            now + kNativeBootFreshness : 0;
    }
    bb_native_boot_publish(now);
    printf("XIGUA boot state: mode=%u query_status=%d stage=%u time_ms=%u\n",
        result == QmOk ? unsigned(mode.operating_mode) : 255u,
        result, bb_native_boot_stage(now), now);
    return true;
}

void bb_native_boot_poll()
{
    auto &state = bb_native_boot;
    const uint32_t now = bb_now_ms();
    const uint64_t now64 = bb_now_ms64();
    const auto *peer = cbq_server_find(&bb_qmux, 2);
    if (!xigua_baseband_control_context_ready(bb_native_control, now64) || !bb_native_boot_powered() || !peer || peer->version != 1 || bb_abp_reset.pending) {
        bb_native_boot_retire();
        return;
    }
    if (state.slot >= 0 && (state.epoch != bb_native_control.epoch ||
        !bb_native_boot_client_current() || !bb_native_boot_peer_current(peer))) bb_native_boot_retire();
    if (state.slot < 0) {
        const int slot = cbq_client_alloc(&bb_qmux, CBQ_INTERNAL, 2);
        if (slot < 0) return;
        state.slot = slot;
        state.epoch = bb_native_control.epoch;
        state.node = peer->node;
        state.port = peer->port;
        state.version = peer->version; state.instance = peer->instance;
    }
    if (state.pending && now >= state.deadline) state.pending = false;
    bb_native_boot_publish(now);
    if (state.pending || now < state.next_query || state.queries >= kNativeBootQueryLimit ||
        now > UINT32_MAX - kNativeBootFreshness) return;
    ++state.queries;
    ++state.transaction;
    uint8_t request[7];
    const unsigned bytes = unsigned(qm_request(QmDmsMode, state.transaction, request, sizeof request));
    state.next_query = now + kNativeBootQueryInterval;
    state.pending = bytes == sizeof request &&
        bb_queue_tx(CBQ_PORT_BASE + unsigned(state.slot), state.node, state.port, request, bytes);
    state.deadline = state.pending ? now + kNativeBootQueryTimeout : 0;
}

unsigned bb_native_boot_event()
{
    const bool ready = bb_native_boot.alive_pending && bb_native_boot_stage(bb_now_ms()) == 3;
    bb_native_boot.alive_pending = false;
    return ready ? kAbpAliveDetected : 0;
}
}
