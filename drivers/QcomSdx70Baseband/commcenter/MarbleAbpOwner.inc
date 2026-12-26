// SPDX-License-Identifier: BSD-2-Clause-Patent
// xigua's reset transaction owns the Apple-facing channels, never the MPSS
// session. All state is serialized with the other QMUX clients by bb_lock.
#include "QcomModem.h"
#include "QcomModemRadio.h"
static uint8_t bb_act_known;
static void bb_carrier_reset();
namespace { bool bb_embedded_selected(); }
extern "C" { extern volatile uint32_t native_xigua_abp[24]; }
#include "CommCenterAbpReset.inc"
static struct {
    uint64_t epoch;
    unsigned generation,node,port;
    uint16_t serial;
    bool lowPower,wake,awaitAlive;
    uint32_t verifiedAt;
} maOwner;
static void maCount(unsigned i) {
    __atomic_fetch_add(native_xigua_abp+i,1u,__ATOMIC_RELAXED);
}
static bool maOwns() {
    const unsigned slot=unsigned(bb_abp_reset.dms_slot);
    if (slot>=bb_qmux.modem_slots || bb_qmux.generation[slot]!=maOwner.generation) return false;
    const auto &c=bb_qmux.client[slot];
    return c.used && c.channel==CBQ_INTERNAL && c.service==2;
}
static bool maCurrent() {
    if (maOwner.epoch!=bb_native_control.epoch ||
        !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms())) return false;
    if (bb_abp_reset.dms_slot<0) return true;
    const auto *peer=cbq_server_find(&bb_qmux,2);
    return maOwns() && peer && peer->node==maOwner.node && peer->port==maOwner.port &&
        peer->version==1 && !peer->instance;
}
static void maCancel() {
    if (!bb_abp_reset.pending) return;
    if (maOwns()) cbq_client_free(&bb_qmux,unsigned(bb_abp_reset.dms_slot));
    bb_abp_reset={};
    maCount(14);
}
static void maStarted() {
    // A reused QRTR port must not accept the previous reset's delayed reply.
    maOwner.epoch=bb_native_control.epoch;
    maOwner.lowPower=maOwner.wake=maOwner.awaitAlive=false;
    if (!maOwner.serial || maOwner.serial>0xffe0u) maOwner.serial=kAbpDmsTransaction;
    bb_abp_reset.transaction=maOwner.serial;
    maCount(5);
}
static bool maEnabled() {
    return native_xigua_abp[0] && bb_embedded_selected() && bb_baseband_service && bb_pci_control &&
        xigua_baseband_control_context_ready(bb_native_control,bb_now_ms());
}
static void maReset() {
    if (!maEnabled()) return;
    if (bb_abp_reset.pending) {maCount(6);return;}
    bb_abp_reset_begin();
    maStarted();
}
static bool maHostReset(const cbq_result &r,const uint8_t *p) {
    if (r.service!=2 || !maEnabled()) return false;
    const bool pending=bb_abp_reset.pending;
    if (!bb_abp_dms_reset(r,p)) return false;
    if (!pending) maStarted();
    maCount(15);
    return true;
}
static bool maReply(const cbq_result &r,const uint8_t *p,unsigned n) {
    if (!bb_abp_reset.pending || bb_abp_reset.dms_slot<0 || r.channel!=CBQ_INTERNAL ||
        r.service!=2 || r.local_port!=CBQ_PORT_BASE+unsigned(bb_abp_reset.dms_slot)) return false;
    if (!maCurrent()) {maCancel();return true;}
    if (!bb_control.powered || bb_sahara.state!=CBS_FINISHED ||
        bb_now_ms()-bb_abp_reset.started_ms>=kAbpResetTimeout) return true;
    QmStatus mode={};
    if (qm_response(QmDmsMode,bb_abp_reset.transaction,p,n,&mode)!=QmOk) return true;
    bb_abp_reset.online=false;
    maOwner.wake=qm_radio_trial_allowed_prior5(&mode);
    maOwner.lowPower=mode.operating_mode==1 && !mode.hardware_restricted && !mode.offline_reason;
    if (!mode.offline_reason) bb_abp_reset_reply(r,p,n);
    maOwner.verifiedAt=bb_now_ms();
    return true;
}
static bool maWakeWindow() {
    const auto &reset=bb_abp_reset;
    return reset.pending && reset.announced && maOwner.wake && maCurrent() &&
        bb_control.powered && bb_sahara.state==CBS_FINISHED &&
        bb_now_ms()-maOwner.verifiedAt<2000 && bb_now_ms()-reset.started_ms<kAbpResetTimeout;
}
static unsigned maBootEvent(unsigned msg) {
    if (msg==kAbpAliveDetected && maOwner.awaitAlive) {
        if (maOwner.epoch==bb_native_control.epoch && !bb_abp_reset.pending) maCount(11);
        maOwner.awaitAlive=false;
    }
    return msg;
}
static unsigned maPoll() {
    auto &reset=bb_abp_reset;
    if (!reset.pending) return 0;
    if (!maCurrent()) {maCancel();return 0;}
    const auto now=bb_now_ms();
    const bool expired=now-reset.started_ms>=kAbpResetTimeout;
    if (reset.online || maOwner.lowPower) {
        // XiguaBasebandBootState separates firmware readiness from RF online.
        // Finish only the reset transaction. The native boot client must
        // obtain its own fresh DMS reply before posting a single alive event.
        if (reset.announced && bb_control.powered && bb_sahara.state==CBS_FINISHED &&
            !expired && now-maOwner.verifiedAt<1000 && maOwns()) {
            cbq_client_free(&bb_qmux,unsigned(reset.dms_slot));
            reset={};
            maOwner.awaitAlive=true;
            maOwner.lowPower=maOwner.wake=false;
            maCount(10);
            return 0;
        }
        reset.online=maOwner.lowPower=false;
    }
    const auto *server=cbq_server_find(&bb_qmux,2);
    if (reset.announced && !expired && !reset.online &&
        (!bb_control.powered || !server || server->version!=1 || server->instance)) return 0;
    const unsigned msg=bb_abp_reset_poll();
    if (reset.dms_slot>=0 && maOwner.serial!=reset.transaction) {
        maOwner.serial=reset.transaction;
        maOwner.node=server->node;maOwner.port=server->port;
        maOwner.generation=bb_qmux.generation[reset.dms_slot];
        maCount(9);
    }
    if (msg==kAbpResetDetected) maCount(7);
    if (!reset.pending && expired && !msg) maCount(13);
    return msg;
}
