/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Explicit iOS power intent is serviced only by the existing MPSS worker. */
#include "QcomModemRadio.h"
#include "XiguaBasebandPowerWake.h"
namespace {
enum NativePowerPhase { PowerIdle, PowerOwner, PowerPrior, PowerSet, PowerBack,
                        PowerRetry, PowerReconcile, PowerDone, PowerFailed };
enum NativePowerPending { PowerNoPending, PowerGetPending, PowerSetPending };
struct NativePowerWake {
    uint64_t epoch = 0;
    uint32_t node = 0, port = 0, version = 0, instance = 0;
    uint32_t requested_ms = 0, operation_deadline = 0, wire_deadline = 0, due = 0, prior_ms = 0;
    uint16_t transaction = 0;
    int slot = -1;
    unsigned reads = 0, request = 0;
    NativePowerPhase phase = PowerIdle;
    NativePowerPending pending = PowerNoPending;
    bool desired_on = false, write_unverified = false, uncertain = false, stopped = false;
};
struct NativePowerLedger {
    uint64_t epoch = 0;
    unsigned sets = 0;
    uint32_t last_set = 0;
    int result = QmOk;
    uint16_t error = 0;
};
NativePowerWake bb_native_power;
NativePowerLedger bb_native_power_ledger;
uint16_t bb_native_power_serial = 0x8980;
unsigned bb_native_power_requests;

bool bb_native_power_blocks_bootstate() { return bb_native_power.write_unverified; }
bool bb_native_power_active()
{
    const auto p = bb_native_power.phase;
    return p != PowerIdle && p != PowerDone && p != PowerFailed;
}
void bb_native_power_release_client()
{
    auto &s = bb_native_power;
    if (s.slot >= 0) cbq_client_free(&bb_qmux, unsigned(s.slot));
    s.slot = -1;
    s.pending = PowerNoPending;
}
void bb_native_power_finish(bool verified)
{
    auto &s = bb_native_power;
    if (s.write_unverified && !verified) {
        s.uncertain = true; s.phase = PowerReconcile; s.pending = PowerNoPending;
        s.due = bb_now_ms() + 1000;
        return;
    }
    if (verified) {
        s.write_unverified = s.uncertain = false;
        bb_native_power_ledger = {s.epoch,0,0,QmOk,0};
    }
    bb_native_power_release_client();
    s.phase = verified ? PowerDone : PowerFailed;
    printf("XIGUA native power: request=%u verified=%u uncertain=%u time_ms=%u\n",
        s.request,unsigned(verified),unsigned(s.uncertain),bb_now_ms());
}
void bb_native_power_request(unsigned selector)
{
    if (selector != CBC_POWER && selector != CBC_RESET_MODEM && selector != CBC_POWERCYCLE) return;
    auto &s = bb_native_power;
    const bool on = bb_control.powered != 0;
    s.desired_on = on;
    if (++bb_native_power_requests < 65)
        printf("XIGUA native power: selector=%u powered=%u request=%u time_ms=%u\n",
            selector,unsigned(on),bb_native_power_requests,bb_now_ms());
    if (!on) {
        if (s.write_unverified) { s.uncertain = true; s.phase = PowerReconcile; }
        else { bb_native_power_release_client(); s.phase = PowerIdle; }
        return;
    }
    if (bb_native_power_active() || s.write_unverified) return;
    const unsigned request = bb_native_power_requests;
    bb_native_power_release_client();
    s = {};
    s.desired_on = true; s.request = request; s.requested_ms = bb_now_ms(); s.phase = PowerOwner;
}
bool bb_native_power_peer_current(const cbq_server *peer)
{
    const auto &s = bb_native_power;
    return peer && peer->version == 1 && peer->version == s.version && peer->instance == s.instance &&
        peer->node == s.node && peer->port == s.port && s.slot >= 0 &&
        unsigned(s.slot) < bb_qmux.modem_slots && bb_qmux.client[s.slot].used &&
        bb_qmux.client[s.slot].channel == CBQ_INTERNAL && bb_qmux.client[s.slot].service == 2;
}
void bb_native_power_context_updated(uint64_t now)
{
    auto &s = bb_native_power;
    if (s.slot < 0) return;
    if (!xigua_baseband_control_context_ready(bb_native_control,now) || s.epoch != bb_native_control.epoch) {
        if (s.write_unverified) {
            s.uncertain = true; s.phase = PowerReconcile; s.pending = PowerNoPending;
            if (s.epoch != bb_native_control.epoch) s.stopped = true;
        } else bb_native_power_finish(false);
    }
}
bool bb_native_power_block_radio_request(const cbq_result &r, const uint8_t *sdu)
{
    if (r.service != 2 || r.channel >= CBQ_CHANNELS || r.len != 11 || sdu[0] != 0 ||
        cbd_rd16(sdu+3) != 0x2e || cbd_rd16(sdu+5) != 4 || sdu[7] != 1 ||
        cbd_rd16(sdu+8) != 1 || sdu[10] > 7) return false;
    if (!bb_native_power_active() && !bb_native_power.write_unverified &&
        (bb_control.powered || sdu[10] != 0)) return false;
    // A real control-power transition is not ready for another RF-mode SET.
    // Return the ordinary protocol error, never a synthetic successful ACK.
    const unsigned n = cbq_private_answer(sdu,r.service,r.cid,52,nullptr,0,bb_out,sizeof bb_out);
    if (!n) return false;
    bb_push(r.channel ? CBH_QMUX2 : CBH_QMUX1,bb_out,n);
    return true;
}
bool bb_native_power_reply(const cbq_result &r,uint32_t node,uint32_t port,const uint8_t *sdu,unsigned size)
{
    auto &s = bb_native_power;
    if (s.slot < 0 || r.kind != CBQ_TO_HOST || r.channel != CBQ_INTERNAL || r.service != 2 ||
        r.local_port != CBQ_PORT_BASE + unsigned(s.slot)) return false;
    const uint32_t now = bb_now_ms();
    const auto *peer = cbq_server_find(&bb_qmux,2);
    if (!xigua_baseband_control_context_ready(bb_native_control,now) || s.epoch != bb_native_control.epoch ||
        !bb_native_power_peer_current(peer)) {
        if (s.write_unverified) { s.uncertain = s.stopped = true; s.phase = PowerReconcile; s.pending = PowerNoPending; }
        else bb_native_power_finish(false);
        return true;
    }
    if (!s.pending || now >= s.wire_deadline || node != s.node || port != s.port) return true;
    const auto pending = s.pending;
    if (pending == PowerSetPending) {
        uint16_t error = 0;
        const int result = qm_radio_mode_reply(s.transaction,sdu,size,&error);
        if (result == QmUnrelated) return true;
        s.pending = PowerNoPending;
        bb_native_power_ledger.result = result; bb_native_power_ledger.error = error;
        printf("XIGUA native power: SET_low_power request=%u attempt=%u status=%d error=%u time_ms=%u\n",
            s.request,bb_native_power_ledger.sets,result,error,now);
        if (result == QmOk) { s.phase = PowerBack; s.due = now+100; }
        else if (result == QmRemoteError) {
            s.write_unverified = false;
            if (error == 52 && bb_native_power_ledger.sets < 3 && s.desired_on) {
                s.phase = PowerRetry; s.due = now+5000;
            } else bb_native_power_finish(false);
        } else {
            s.uncertain = true; s.phase = PowerReconcile; s.due = now+1000;
        }
        return true;
    }
    QmStatus mode = {};
    const int result = qm_response(QmDmsMode,s.transaction,sdu,size,&mode);
    if (result == QmUnrelated) return true;
    s.pending = PowerNoPending;
    printf("XIGUA native power: GET request=%u status=%d mode=%u uncertain=%u time_ms=%u\n",
        s.request,result,result==QmOk ? unsigned(mode.operating_mode) : 255u,unsigned(s.uncertain),now);
    if (result != QmOk) {
        if (s.write_unverified) { s.uncertain = true; s.phase = PowerReconcile; }
        else s.phase = PowerPrior;
        s.due = now+1000; return true;
    }
    if (mode.operating_mode == 5) bb_native_boot_mode_event(5);
    if (s.write_unverified) {
        if (mode.operating_mode == 1) bb_native_power_finish(true);
        else { s.phase = s.uncertain ? PowerReconcile : PowerBack; s.due = now+1000; }
        return true;
    }
    if (!s.desired_on || !bb_control.powered) { bb_native_power_release_client(); s.phase = PowerIdle; return true; }
    if (mode.operating_mode <= 3 || mode.operating_mode == 6 || mode.operating_mode == 7) {
        bb_native_power_finish(true); return true;
    }
    if (mode.operating_mode == 4) { s.phase = PowerPrior; s.due = now+1000; return true; }
    if (!qm_radio_trial_allowed_prior5(&mode)) { bb_native_power_finish(false); return true; }
    const auto &ledger = bb_native_power_ledger;
    if (ledger.sets && !qm_radio_retry_allowed_prior5(ledger.result,ledger.error,ledger.sets,&mode)) {
        bb_native_power_finish(false); return true;
    }
    if (ledger.sets && now-ledger.last_set < 5000) {
        s.phase = PowerRetry; s.due = ledger.last_set+5000; return true;
    }
    s.prior_ms = now; s.phase = PowerSet; s.due = now;
    return true;
}
void bb_native_power_poll()
{
    auto &s = bb_native_power;
    if (!bb_native_power_active()) return;
    const uint32_t now = bb_now_ms();
    if (!s.desired_on && !s.write_unverified) { bb_native_power_release_client(); s.phase = PowerIdle; return; }
    if (!xigua_baseband_control_context_ready(bb_native_control,now)) {
        bb_native_power_context_updated(now);
        if (!s.write_unverified && now-s.requested_ms >= 30000) bb_native_power_finish(false);
        return;
    }
    if (!s.write_unverified &&
        ((s.phase == PowerOwner && now-s.requested_ms >= 30000) ||
         (s.operation_deadline && now >= s.operation_deadline))) {
        bb_native_power_finish(false); return;
    }
    const auto *peer = cbq_server_find(&bb_qmux,2);
    if (!peer || peer->version != 1) return;
    // Only the existing, explicit power-on request can leave mode 5.
    // Re-read the mode on this client's own port before the bounded wake.
    if (s.stopped || (bb_abp_reset.pending && !maWakeWindow())) return;
    if (s.slot >= 0 && (s.epoch != bb_native_control.epoch || !bb_native_power_peer_current(peer))) {
        if (s.write_unverified) { s.uncertain = s.stopped = true; s.pending = PowerNoPending; s.phase = PowerReconcile; }
        else bb_native_power_finish(false);
        return;
    }
    if (s.phase == PowerOwner) {
        if (!xigua_baseband_control_context_has_margin(bb_native_control, bb_now_ms64(), 25000)) {
            bb_native_power_finish(false); return;
        }
        if (bb_native_power_ledger.epoch != bb_native_control.epoch)
            bb_native_power_ledger = {bb_native_control.epoch,0,0,QmOk,0};
        s.slot = cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,2);
        if (s.slot < 0) { bb_native_power_finish(false); return; }
        s.epoch = bb_native_control.epoch; s.node = peer->node; s.port = peer->port;
        s.version = peer->version; s.instance = peer->instance;
        s.operation_deadline = now+20000; s.phase = PowerPrior; s.due = now;
    }
    if (s.pending) {
        if (now < s.wire_deadline) return;
        if (s.write_unverified) { s.uncertain = true; s.phase = PowerReconcile; }
        else s.phase = PowerPrior;
        s.pending = PowerNoPending; s.due = now+1000;
    }
    if (now >= s.operation_deadline) {
        if (s.write_unverified) { s.uncertain = true; s.phase = PowerReconcile; }
        else { bb_native_power_finish(false); return; }
    }
    if (now < s.due) return;
    if (s.phase == PowerRetry) s.phase = PowerPrior;
    if (bb_native_power_serial == UINT16_MAX) { s.stopped = true; bb_native_power_finish(false); return; }
    uint8_t request[11]; unsigned bytes = 0;
    if (s.phase == PowerSet) {
        if (!s.desired_on || !bb_control.powered || now-s.prior_ms >= 1000 ||
            !xigua_baseband_control_context_has_margin(bb_native_control, bb_now_ms64(), 8000) ||
            now+6000 >= s.operation_deadline ||
            bb_native_power_ledger.sets >= 3) { s.phase = PowerPrior; s.due = now+1000; return; }
        s.transaction = ++bb_native_power_serial;
        bytes = unsigned(xigua_baseband_low_power_request(s.transaction,request,sizeof request));
        if (bytes && bb_queue_tx(CBQ_PORT_BASE+unsigned(s.slot),s.node,s.port,request,bytes)) {
            s.pending = PowerSetPending; s.write_unverified = true;
            ++bb_native_power_ledger.sets; bb_native_power_ledger.last_set = now;
            bb_native_power_ledger.result = QmMalformed; bb_native_power_ledger.error = 0;
        } else { s.phase = PowerPrior; s.due = now+1000; }
    } else {
        if (s.reads >= (s.write_unverified ? 128u : 16u)) {
            if (s.write_unverified) s.stopped = s.uncertain = true;
            else bb_native_power_finish(false);
            return;
        }
        ++s.reads; s.transaction = ++bb_native_power_serial;
        bytes = unsigned(qm_request(QmDmsMode,s.transaction,request,sizeof request));
        if (bytes && bb_queue_tx(CBQ_PORT_BASE+unsigned(s.slot),s.node,s.port,request,bytes)) s.pending = PowerGetPending;
        else s.due = now+1000;
    }
    s.wire_deadline = s.pending ? now+3000 : 0;
}
}
