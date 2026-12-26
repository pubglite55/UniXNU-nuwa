/* SPDX-License-Identifier: BSD-2-Clause-Patent */
enum class VoiceBindingState : uint8_t { Unbound, Pending, Confirmed };

struct VoiceBinding {
    uint32_t node;
    uint32_t port;
    uint32_t deadline_ms;
    uint16_t transaction;
    uint8_t sub;
    VoiceBindingState state;
    uint32_t generation, route;
    uint64_t epoch, cookie;
    bool suspended;
};

static VoiceBinding bb_voice_bindings[CBQ_MAX_CLIENTS];
static uint32_t bb_voice_sub_calls[2][16 * 3];
static unsigned bb_voice_sub_count[2];

static XiguaVoiceCallTable mvHostTable;
static uint32_t mvSource[2]; // source QRTR slot + 1, zero when withdrawn
static void mvCount(unsigned sub,unsigned i) {
    auto *p=native_xigua_voice_host[sub]+i;
    *p=*p+1;
}
static void mvMerge() {
    if (bb_voice_sub_count[0]+bb_voice_sub_count[1]>16) {
        xigua_voice_calls_reset(mvHostTable);
        mvCount(0,11);mvCount(1,11);
        return;
    }
    uint32_t merged[16 * 3] = {};
    unsigned total = 0;
    for (unsigned s = 0; s < 2 && total < 16; ++s) {
        for (unsigned i = 0; i < bb_voice_sub_count[s] && total < 16; ++i) {
            merged[total * 3] = bb_voice_sub_calls[s][i * 3];
            merged[total * 3 + 1] = bb_voice_sub_calls[s][i * 3 + 1];
            merged[total * 3 + 2] = bb_voice_sub_calls[s][i * 3 + 2];
            ++total;
        }
    }
    if (!xigua_voice_calls_snapshot(mvHostTable,merged,total))
        xigua_voice_calls_reset(mvHostTable);
}
static void mvWithdrawLine(unsigned);
extern "C" { extern volatile uint64_t native_xigua_socket_cookie[2]; }
extern "C" { volatile uint32_t native_xigua_voice_routes[2][4]; }
static void mvClearSource(unsigned slot) {
    const unsigned sub=bb_voice_bindings[slot].sub;
    if (mvSource[sub]!=slot+1) return;
    mvSource[sub]=0;
    bb_voice_sub_count[sub]=0;
    memset(bb_voice_sub_calls[sub],0,sizeof bb_voice_sub_calls[sub]);
    auto *v=native_xigua_voice_host[sub];
    v[8]=v[9]=v[10]=0;
    mvMerge();
}
static void mvDrop(unsigned slot) {
    auto &b=bb_voice_bindings[slot];
    if (b.state==VoiceBindingState::Unbound) return;
    if (b.state==VoiceBindingState::Confirmed) mvWithdrawLine(b.sub);
    const unsigned sub=b.sub;
    if (b.state==VoiceBindingState::Confirmed) {
        auto *v=native_xigua_voice_host[sub];
        if (v[5]) v[5]=v[5]-1;
        mvCount(sub,4);
        mvClearSource(slot);
    }
    b={};
}
static bool mvCurrent(unsigned slot) {
    auto &b=bb_voice_bindings[slot];
    const auto &c=bb_qmux.client[slot];
    const auto *peer=cbq_server_find(&bb_qmux,9);
    if (!c.used || c.service!=9 || c.channel>=CBQ_CHANNELS || b.generation!=bb_qmux.generation[slot] ||
        !peer || peer->node!=b.node || peer->port!=b.port || b.epoch!=bb_native_control.epoch ||
        !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms())) return false;
    // xigua binds VOICE to the QMUX client, independently of NAS polling.
    // Retain that transaction across a same-card refresh, never its calls.
    const auto cookie=__atomic_load_n(native_xigua_socket_cookie+b.sub,__ATOMIC_ACQUIRE);
    auto *stats=native_xigua_voice_routes[b.sub];
    if (b.cookie && b.cookie!=cookie) {
        ++stats[2];
        if (b.state!=VoiceBindingState::Confirmed) return false;
        // An explicit 0x44 binds the QMUX client to the subscription.
        // Withdraw the old call first. A replacement may only use the
        // same live client, confirmed peer and original physical socket.
        mvWithdrawLine(b.sub);mvClearSource(slot);
        b.route=0;b.suspended=true;b.cookie=cookie;
    }
    if (uint32_t(cookie)) b.cookie=cookie;
    const unsigned route=mtRoute(b.sub);
    if (route && (route!=uint32_t(cookie) || route!=0x101u*(b.sub+1))) {++stats[2];return false;}
    if (b.suspended && route && !(native_xigua_carrier[3]&(1u<<b.sub))) return true;
    if (!route && b.route && !b.suspended) {
        b.suspended=true;
        ++stats[0];
        mvWithdrawLine(b.sub);
        mvClearSource(slot);
    }
    if (route) {
        if (b.suspended) ++stats[1];
        b.route=route;
        b.suspended=false;
    }
    return true;
}
#include "../ims/QcomSystemCall.inc"
#include "MarbleVoiceFormatter.inc"
static void mvPoll() {
    const auto now=bb_now_ms();
    for (unsigned i=0;i<CBQ_MAX_CLIENTS;++i) {
        auto &b=bb_voice_bindings[i];
        if (b.state==VoiceBindingState::Unbound) continue;
        if (!mvCurrent(i)) mvDrop(i);
        else if (b.state==VoiceBindingState::Pending && int32_t(now-b.deadline_ms)>=0) {
            mvCount(b.sub,3);mvDrop(i);
        }
    }
    mvSystemPoll();
}
static VoiceBinding *bb_voice_binding(const cbq_result &r)
{
    const unsigned slot = r.local_port - CBQ_PORT_BASE;
    return r.service == 9 && r.channel != CBQ_INTERNAL && slot < CBQ_MAX_CLIENTS
        ? &bb_voice_bindings[slot] : nullptr;
}

static void bb_voice_bind_sent(const cbq_result &r, const uint8_t *original, const uint8_t *wire)
{
    auto *binding = bb_voice_binding(r);
    if (!binding || !original || !wire || r.len < CBQ_SDU_HDR) return;
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if (cbd_rd16(original + 3)!=0x44) {mvSent(slot,r,wire);return;}
    mvDrop(slot);
    if (native_xigua_voice2[0] && r.len == 11 && wire[0]==CBQ_QMI_REQUEST &&
        cbd_rd16(wire+5)==4 && cbd_rd16(wire+3)==0x44 && wire[7] == 1 && cbd_rd16(wire + 8) == 1 && wire[10] <= 1) {
        *binding = {r.node, r.port, bb_now_ms() + 2000, cbd_rd16(wire + 1), wire[10], VoiceBindingState::Pending,
                    bb_qmux.generation[slot],0,bb_native_control.epoch,0,false};
        if (!mvCurrent(slot)) {mvDrop(slot);return;}
        mvCount(wire[10],0);
    }
}

static void bb_voice_peer_removed(uint32_t node, uint32_t port)
{
    for (unsigned slot=0;slot<CBQ_MAX_CLIENTS;++slot) {
        const auto &b=bb_voice_bindings[slot];
        if (b.node==node && b.port==port) mvDrop(slot);
    }
}

// Like xigua, adapt only the private QMUX copy after recording the real call list.
static void bb_voice_status_reply(const cbq_result &r, uint32_t node, uint32_t port,
                                  uint8_t *sdu, uint32_t size)
{
    auto *binding = bb_voice_binding(r);
    if (!binding || binding->state == VoiceBindingState::Unbound ||
        binding->node != node || binding->port != port ||
        size < CBQ_SDU_HDR || cbd_rd16(sdu + 5) != size - CBQ_SDU_HDR || !cbd_sdu_ok(sdu, size))
        return;
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if (!mvCurrent(slot)) {mvDrop(slot);return;}
    const unsigned message = cbd_rd16(sdu + 3);
    if (sdu[0] == CBQ_QMI_RESPONSE && message == 0x44) {
        if (binding->state == VoiceBindingState::Pending && cbd_rd16(sdu + 1) == binding->transaction) {
            const auto *result=mwds_unique(sdu,size)?mwds_field(sdu,size,2,4):nullptr;
            const bool confirmed = int32_t(bb_now_ms() - binding->deadline_ms) < 0 && result && !cbd_rd32(result);
            mvCount(binding->sub,confirmed?1:2);
            if (confirmed) mvCount(binding->sub,5);
            binding->state = confirmed ? VoiceBindingState::Confirmed : VoiceBindingState::Unbound;
        }
        return;
    }
    if (binding->suspended || !binding->route) {
        ++native_xigua_voice_routes[binding->sub][3];
        return;
    }
    if (binding->state==VoiceBindingState::Confirmed && sdu[0]==CBQ_QMI_RESPONSE)
        mvResponse(slot,sdu,size);
    if (binding->state != VoiceBindingState::Confirmed || sdu[0] != CBQ_QMI_INDICATION || message != 0x2e)
        return;
    unsigned bytes = 0;
    const auto *calls = cbd_find(sdu, size, 1, &bytes);
    const unsigned line=binding->sub;
    if (!calls || !bytes || calls[0]>16 || bytes!=1u+7u*calls[0] || !mwds_unique(sdu,size)) {
        mvCount(line,7);mvWithdraw();return;
    }
    for (unsigned i=0;i<calls[0];++i) {
        const auto *c=calls+1+7*i;
        if (!c[0] || !c[1] || c[1]>9 || !c[3] || c[3]>2) {mvCount(line,7);mvWithdraw();return;}
        for (unsigned j=0;j<i;++j) if (calls[1+7*j]==c[0]) {mvCount(line,7);mvWithdraw();return;}
    }
    // Preserve the other subscription when this client reports an empty list.
    {
        const unsigned sub = binding->sub < 2 ? binding->sub : 0;
        unsigned count = 0;
        for (unsigned i = 0; i < calls[0]; ++i) {
            const auto *call = calls + 1 + 7 * i;
            if (call[2] != 2 || (call[4] != 4 && call[4] != 8)) continue;
            bb_voice_sub_calls[sub][count * 3] = call[0] | (sub << 8);
            bb_voice_sub_calls[sub][count * 3 + 1] = call[1];
            bb_voice_sub_calls[sub][count * 3 + 2] = call[3];
            ++count;
        }
        bb_voice_sub_count[sub] = count;
        mvSource[sub]=slot+1;
        mvCount(sub,6);
        auto *v=native_xigua_voice_host[sub];
        v[8]=count;v[9]=v[10]=0;
        for (unsigned i=0;i<count;++i) {
            const unsigned state=bb_voice_sub_calls[sub][i*3+1];
            if (state==2 || state==6) mvCount(sub,9);
            if (state==3) mvCount(sub,10);
        }
        mvMerge();
        mvNoteHost(sub,sdu,size,calls[0]);
        mvFormatCalls(sdu+(calls-sdu),sub);
    }
}
