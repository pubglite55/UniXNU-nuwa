// SPDX-License-Identifier: BSD-2-Clause-Patent
// xigua's two-stage carrier notifications, serialized by the bridge lock.
// Use CommCenter's own reads and the existing physical slot snapshot.
// No extra file operation or logging of EF data.
extern "C" void marble_uim_changed(const uint8_t *,unsigned);
extern "C" { volatile uint32_t native_xigua_carrier[16]; }
#include "XiguaNasImsPref.h"
extern "C" { volatile uint32_t native_xigua_usim_view[4]; }
static uint32_t mcUsimView(const uint8_t *p,unsigned n,uint8_t *out,unsigned room) {
    if (!p || n<7 || cbd_rd16(p+5)!=n-7 || !cbd_sdu_ok(p,n)) return 0;
    const bool get=p[0]==2 && cbd_rd16(p+3)==0x2f;
    const bool ind=p[0]==4 && cbd_rd16(p+3)==0x32;
    if (!get && !ind) return 0;
    // As in xigua bb_uim_card_observe, handle 0x32 before hiding CSIM.
    // Cold start remains under the normal UIM discovery sequence.
    if (ind && native_xigua_carrier[0] && !bb_esim.freeze && !bb_esim.route_failed)
        marble_uim_changed(p,n);
    auto *v=native_xigua_usim_view;
    ++v[ind];
    int removed=0;
    const auto size=xigua_uim_strip_csim_when_usim_ready(CBD_SVC_UIM,p,n,out,room,&removed);
    if (!size || !removed || size>=n || size>room || !cbd_sdu_ok(out,size)) return 0;
    ++v[2+ind];
    return size;
}
static uint8_t bb_act_channel, bb_act_cid;
static uint32_t mcRoute[2],mcClientIndex,mcGeneration;
extern "C" { extern volatile uint64_t native_xigua_socket_cookie[2]; }
static uint64_t mcEpoch,mcCookie[2];
static uint32_t mcRefreshUntil[2];
static bool mcReinsert[2];
static void mcForget(unsigned sub);
static void mcCount(unsigned i) {
    auto *v=native_xigua_carrier+i;
    *v=*v+1;
}
static bool mcClient(const cbq_result &r) {
    const unsigned index=r.local_port-CBQ_PORT_BASE;
    if (index>=bb_qmux.modem_slots || r.channel>=CBQ_CHANNELS) return false;
    const auto &c=bb_qmux.client[index];
    return c.used && c.service==r.service && c.cid==r.cid && c.channel==r.channel;
}
static bool mcRegistered() {
    if (!bb_act_known || mcClientIndex>=bb_qmux.modem_slots) return false;
    const auto &c=bb_qmux.client[mcClientIndex];
    if (c.used && c.service==CBD_SVC_BSP && c.cid==bb_act_cid && c.channel<CBQ_CHANNELS &&
        (c.channel?CBH_QMUX2:CBH_QMUX1)==bb_act_channel &&
        bb_qmux.generation[mcClientIndex]==mcGeneration) return true;
    bb_act_known=0;
    native_xigua_carrier[3]=0;
    return false;
}
static bool mcCurrent(unsigned sub) {
    return sub<2 && mcEpoch==bb_native_control.epoch && mcRoute[sub] &&
        mcRoute[sub]==mnRoute(sub) && !mcRefreshUntil[sub] &&
        mcCookie[sub]==__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE) && !bb_esim.freeze && !bb_esim.route_failed;
}
static int mcSubscription(const uint8_t *p,unsigned n) {
    const int slot=cbd_uim_read_slot(p,n);
    if (slot<0) return -1;
    uint32_t len=0;
    const auto *session=cbd_find(p,n,1,&len);
    if (!session || len<2 || session[1]!=len-2) return -1;
    // Primary/secondary provisioned sessions name the subscription. Card and
    // non-provisioning sessions name a logical slot which can be remapped.
    if (session[0]<4) return slot;
    int found=-1;
    for (unsigned sub=0;sub<2;++sub) {
        if (!mcCurrent(sub) || (mcRoute[sub]&255)!=unsigned(slot+1)) continue;
        if (found>=0) return -1;
        found=int(sub);
    }
    return found;
}
#include "MarbleLineInfo.inc"
#include "MarbleSimState.inc"
static void mcForget(unsigned sub) {
    mcRefreshUntil[sub]=0;
    bb_iccid_known[sub]=bb_imsi_known[sub]=bb_slot_prov_ready[sub]=0;
    bb_iccid_time[sub]=0;
    memset(bb_iccid[sub],0,sizeof bb_iccid[sub]);
    memset(bb_imsi[sub],0,sizeof bb_imsi[sub]);
    for (auto &q:bb_sim_reads) if (q.used && q.sim_slot==sub) q={};
}
static void bb_carrier_reset() {
    bb_act_known=bb_act_channel=bb_act_cid=0;
    mcClientIndex=mcGeneration=bb_sim_next=0;
    mcEpoch=bb_native_control.epoch;
    mcReinsert[0]=mcReinsert[1]=false;
    for (unsigned sub=0;sub<2;++sub) {mcForget(sub);mcRoute[sub]=0;}
    native_xigua_carrier[3]=0;
    mcCount(12);
}
static void mcUimGone() {
    for (unsigned sub=0;sub<2;++sub) {mcForget(sub);mcRoute[sub]=0;}
    mcReinsert[0]=mcReinsert[1]=false;
    if (mcRegistered()) bb_activation_indicate(false);
    mcCount(13);
}
static void mcPoll() {
    if (mcEpoch!=bb_native_control.epoch) bb_carrier_reset();
    bool withdraw=false;
    for (unsigned sub=0;sub<2;++sub) {
        const uint32_t next=mnRoute(sub);
        const auto cookie=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
        const bool same=mcRoute[sub] && mcCookie[sub]==cookie && uint32_t(cookie)==mcRoute[sub];
        // Never accept a file response across a refresh. A verified socket
        // may briefly personalize again while the other USIM starts up.
        if (same && !next) {
            const auto now=bb_now_ms();
            if (!mcRefreshUntil[sub]) {
                for (auto &q:bb_sim_reads) if (q.used && q.sim_slot==sub) q={};
                mcRefreshUntil[sub]=(now+5000u)|1u;
                // Do not report a removal for a short personalization of
                // the same socket. File responses remain blocked by mcCurrent.
                // A real removal changes the cookie and withdraws immediately.
            }
            if (int32_t(now-mcRefreshUntil[sub])<0) continue;
        }
        if (next==mcRoute[sub] && cookie==mcCookie[sub]) {
            if (mcRefreshUntil[sub]) {
                mcRefreshUntil[sub]=0;
                if (!(native_xigua_carrier[3]&(1u<<sub))) withdraw=true;
            }
            continue;
        }
        if (mcRoute[sub]) {
            if (bb_slot_prov_ready[sub] && bb_iccid_known[sub]) mcReinsert[sub]=true;
            withdraw=true;mcCount(14+sub);
        }
        mcForget(sub);mcRoute[sub]=next;mcCookie[sub]=cookie;
    }
    if (withdraw) bb_activation_indicate(true);
    if (!bb_esim.freeze && !bb_esim.route_failed) bb_activation_prov_poll(bb_now_ms());
}
static void mcRegister(unsigned channel,const cbq_result &r) {
    if (!mcClient(r) || r.service!=CBD_SVC_BSP || channel!=unsigned(r.channel?CBH_QMUX2:CBH_QMUX1)) return;
    mcPoll();
    bb_act_known=1;bb_act_channel=uint8_t(channel);bb_act_cid=r.cid;
    mcClientIndex=r.local_port-CBQ_PORT_BASE;
    mcGeneration=bb_qmux.generation[mcClientIndex];
    ++bb_activations;
    mcCount(0);
    bb_activation_indicate(false);
    if ((bb_iccid_known[0] && bb_slot_prov_ready[0]) || (bb_iccid_known[1] && bb_slot_prov_ready[1]))
        bb_activation_indicate(true);
}

// After a tray cycle the host can read both EFs before the new route
// exists. Use only the current slot's validated 0x47 data in that case.
// Never carry an IMSI or ICCID across a physical removal.
static void mcRecoverSlot(uint64_t epoch,unsigned sub,unsigned route,uint64_t cookie,const uint8_t *ef,bool inserted) {
    if (!ef || sub>=2 || !route || epoch!=bb_native_control.epoch ||
        !xigua_baseband_control_context_ready(bb_native_control,bb_now_ms()) ||
        bb_esim.freeze || bb_esim.route_failed) return;
    mcPoll();
    if (!mcCurrent(sub) || route!=mcRoute[sub] || cookie!=mcCookie[sub] ||
        uint32_t(cookie)!=route || !mcRegistered()) return;
    // An empty socket can become populated for the first time after
    // launch. The MPSS worker tags only the generation following a real
    // empty -> present edge. No identity is borrowed from the other slot.
    // If the host missed cold discovery, the same verified slot reply
    // can supply the card after NAS registers. Never synthesize an identity.
    const bool cold=!bb_iccid_known[sub] && (cookie>>32) && route==0x101u*(sub+1) &&
        bb_nas_slot_registered(sub);
    if (!cold && !mcReinsert[sub] && !(inserted && (cookie>>32) && route==0x101u*(sub+1))) return;
    if (bb_iccid_known[sub]) {mcReinsert[sub]=false;return;}
    uint8_t value[CBD_ICCID_BYTES];
    if (!cbd_iccid_from_ef(ef,sizeof value,value) || value[0]!=0x89) return;
    for (unsigned i=0;i<sizeof value;++i) {
        const unsigned lo=value[i]&15;
        if ((value[i]>>4)>9 || (lo>9 && !(i+1==sizeof value && lo==15))) return;
    }
    memcpy(bb_iccid[sub],value,sizeof value);
    bb_iccid_known[sub]=1;
    bb_iccid_time[sub]=bb_now_ms();
    mcReinsert[sub]=false;
    mcCount(6+sub);
    bb_activation_prov_poll(bb_now_ms());
}
extern "C" void marble_carrier_slot(uint64_t epoch,unsigned sub,unsigned route,
                                    uint64_t cookie,const uint8_t *ef,bool inserted) {
    if (!bb_lock) return;
    IOLockLock(bb_lock);
    mcRecoverSlot(epoch,sub,route,cookie,ef,inserted);
    IOLockUnlock(bb_lock);
}
