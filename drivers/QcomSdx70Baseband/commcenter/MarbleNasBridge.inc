// SPDX-License-Identifier: BSD-2-Clause-Patent
// Same bb_lock and QMUX owner as xigua. No per-host modem client or
// default data switch is created by the NAS relay.
extern "C" {
extern volatile int32_t native_xigua_nas2[16],native_xigua_nas_routes[2][12];
extern volatile int32_t native_xigua_nas[16],native_xigua_voice[40],native_xigua_voice2[40];
}
extern "C" {
volatile uint32_t native_xigua_signal_ui[8];
volatile uint32_t native_xigua_nas_delivery[2][12];
volatile uint32_t native_xigua_signal_routes[2][12];
}
static bool mnBindUnavailable[CBQ_MAX_CLIENTS];
extern "C" { volatile uint32_t native_xigua_call_nas[2][6]; }
// Either NAS owner can be briefly absent during a carrier refresh. Hold
// only the explicit bind transaction, never commands or signal payloads.
// Use the standard xigua response path once this exact NAS owner is ready.
extern "C" {
extern volatile uint32_t native_xigua_nas_starting,native_xigua_carrier[16];
extern volatile uint64_t native_xigua_socket_cookie[2];
volatile uint32_t native_xigua_nas_wait[5];
}
struct MarbleNasBind {
    uint64_t epoch,cookie;
    uint32_t generation,started,node,port;
    uint16_t txn;
    uint8_t sub;
};
struct MnPresented {
    uint64_t epoch,cookie;
    uint32_t generation,node,port;
    unsigned sub;
};
#include "MarbleNasState.inc"
// The service domain and the domains the cell offers, at the start of a system information TLV: 2 is data only, 3 voice and data.
constexpr unsigned kNasLteSystemInfo=0x19;
static void mnPromoteDomain(uint8_t *p,unsigned bytes,unsigned tlv) {
    unsigned len=0;
    const auto *info=cbd_find(p,bytes,tlv,&len);
    if (!info || len<4) return;
    auto *domain=p+(info-p);
    if (domain[0]==1 && domain[1]==2) domain[1]=3;
    if (domain[2]==1 && domain[3]==2) domain[3]=3;
}
// Adapt xigua CommCenterNasState::bb_nas_promote_nr_domain on the owned
// host copy only. CommCenter suppresses bars on a data-only line even
// when the modem is carrying voice over IMS. Keep MPSS state unmodified.
static void mnVoiceDomain(unsigned sub,uint8_t *p,unsigned bytes) {
    const auto &o=bb_nas_state.owners[sub];
    const unsigned now=bb_now_ms();
    if (!mnCurrent(sub,o) || !o.registered || o.epoch!=bb_native_control.epoch ||
        !bb_nas_control_ready(now) || !mtCellularVoice(sub,now)) return;
    // A partial 0x4e can omit VoPS. Use only this owner's latest observation.
    auto pref=o.ims_pref;
    if (p[0]==2) pref={};
    xigua_nas_ims_pref_observe_sysinfo(&pref,p,bytes);
    unsigned len=0;
    // LTE: a network that carries voice over IMS attaches the phone for data only.
    const auto *lte=cbd_find(p,bytes,XIGUA_NAS_TLV_LTE_STATUS,&len);
    if (lte && len==3 && lte[0]==2 && pref.lte_service && pref.lte_vops) mnPromoteDomain(p,bytes,kNasLteSystemInfo);
    const unsigned status=p[0]==2?XIGUA_NAS_TLV_NR_STATUS_RESP:XIGUA_NAS_TLV_NR_STATUS_IND;
    const auto *nr=cbd_find(p,bytes,status,&len);
    // SM7475 reports 2/0 on both NR SA lines even during registered IMS
    // service. Match xigua's service-status check, not the second byte.
    if (!nr || len!=3 || nr[0]!=2) return;
    if (!pref.nr_service || !pref.nr_vops) return;
    xigua_nas_ims_pref_promote_nr_vops(p,bytes);
    mnPromoteDomain(p,bytes,status+1);
}
// Both subscriptions can use QMUX1. Resolve the actual NAS client at
// enqueue time, before a CID is reused. Do not retain names or PLMNs.
extern "C" {
extern volatile uint64_t native_xigua_confirmed_empty[2];
volatile uint32_t native_xigua_nas_withdraw[2];
}
#define mnPresented (bb_nas_state.presented)
static void mnTrackService(unsigned slot,unsigned sub,const uint8_t *p,unsigned bytes) {
    const auto &o=bb_nas_state.owners[sub];
    const auto cookie=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
    if (!bb_nas_owner_active(sub) || !(cookie>>32) || uint32_t(cookie)!=0x101u*(sub+1) ||
        mnRoute(sub)!=uint32_t(cookie)) return;
    unsigned a=0,b=0;
    const auto *lte=cbd_find(p,bytes,0x14,&a);
    const auto *nr=cbd_find(p,bytes,p[0]==4?0x4c:0x4a,&b);
    if ((lte && a==3 && lte[0]==2) || (nr && b==3 && nr[0]==2))
        mnPresented[slot]={bb_native_control.epoch,cookie,bb_qmux.generation[slot],
                           o.client.node,o.client.port,sub};
    else if (lte && a==3 && nr && b==3) mnPresented[slot]={};
}
static void mnWithdrawEmpty() {
    // The NAS owner is released as soon as its route goes away, often
    // before MPSS can forward loss of service to the original subscriber.
    const auto *peer=cbq_server_find(&bb_qmux,kNasService);
    if (!peer || !bb_nas_control_ready(bb_now_ms())) return;
    for (unsigned i=0;i<bb_qmux.modem_slots && i<CBQ_MAX_CLIENTS;++i) {
        auto &seen=mnPresented[i];
        if (!seen.epoch) continue;
        const auto sub=seen.sub;
        if (!mnHostCurrent(i) || seen.generation!=bb_qmux.generation[i] ||
            seen.epoch!=bb_native_control.epoch || seen.node!=peer->node || seen.port!=peer->port ||
            bb_nas_host_sub(i)!=sub || mnBindUnavailable[i]) {seen={};continue;}
        const auto cookie=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
        if (cookie==seen.cookie) continue;
        if (uint32_t(cookie) || (cookie>>32)!=(seen.cookie>>32)+1) {seen={};continue;}
        if (mnRoute(sub) || __atomic_load_n(native_xigua_confirmed_empty+sub,__ATOMIC_ACQUIRE)!=cookie) continue;
        seen={};
        if (!bb_nas_state.hosts[i].subscribed) continue;
        const uint8_t loss[]={4,1,0,kNasSystemIndication,0,12,0,
                              0x14,3,0,0,0,0, 0x4c,3,0,0,0,0};
        const auto &c=bb_qmux.client[i];
        uint8_t frame[CBQ_HDR+sizeof loss]={};
        cbq_frame_header(frame,sizeof loss,kNasService,c.cid);
        memcpy(frame+CBQ_HDR,loss,sizeof loss);
        bb_push(c.channel?CBH_QMUX2:CBH_QMUX1,frame,sizeof frame);
        ++native_xigua_nas_withdraw[sub];
    }
}
static void mnQueued(unsigned channel,uint8_t *frame,unsigned n) {
    if (!mnStorage || n<CBQ_HDR+7 || frame[4]!=kNasService || channel>=CBQ_CHANNELS) return;
    const int slot=cbq_client_find(&bb_qmux,channel,kNasService,frame[5]);
    if (slot<0 || !mnHostCurrent(unsigned(slot)) || mnBindUnavailable[slot]) return;
    const unsigned sub=bb_nas_host_sub(unsigned(slot));
    if (sub>1) return;
    auto *p=frame+CBQ_HDR;
    const unsigned bytes=n-CBQ_HDR,msg=cbd_rd16(p+3);
    if (cbd_rd16(p+5)!=bytes-7 || !cbd_sdu_ok(p,bytes)) return;
    if ((p[0]==4 && msg==kNasSystemIndication) ||
        (p[0]==2 && msg==QmNasSystemInfo && !cbd_error(p,bytes)))
    {
        mnTrackService(unsigned(slot),sub,p,bytes);
        mnVoiceDomain(sub,p,bytes);
    }
    auto *v=native_xigua_nas_delivery[sub];
    if (p[0]==4) {
        if (msg==kNasServingSystem) ++v[0];
        if (msg==kNasSystemIndication) ++v[1];
        if (msg==kNasOperatorNameIndication) ++v[2];
        if (msg==kNasSignalIndication) ++v[3];
    } else if (p[0]==2) {
        if (msg==XIGUA_NAS_IMS_CALL_STATE) ++native_xigua_call_nas[sub][4+!!cbd_error(p,bytes)];
        const unsigned index=msg==kNasServingSystem?4:msg==QmNasSystemInfo?5:
            msg==kNasGetOperatorName || msg==kNasGetPlmnName?6:msg==kNasGetSignal?7:0;
        if (index) ++v[index+(cbd_error(p,bytes)?4:0)];
    }
}
static void mnCancelBind(unsigned slot) {
    if (!bb_nas_state.waiting[slot].txn) return;
    bb_nas_state.waiting[slot]={};
    --bb_nas_state.waitingCount;
}
// A new bind selects another NAS owner. Requests this client sent before it
// still need their answer, or CommCenter's ATCS timer resets the baseband.
static void mnFinishRelays(unsigned slot) {
    const auto &c=bb_qmux.client[slot];
    for (auto &e:bb_nas_state.relay) {
        if (!e.modem_txn || e.slot!=slot) continue;
        const auto old=e;
        e={};
        if (!mnRelayCurrent(old)) continue;
        const auto n=cbq_private_message(CBQ_QMI_RESPONSE,old.host_txn,old.message,kNasService,c.cid,
                                         kNasInformationUnavailable,nullptr,0,bb_out,sizeof bb_out);
        if (n) bb_push(c.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
    }
}
static uint64_t mnCookie(unsigned sub) {
    return __atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
}
static bool mnStarting(unsigned sub,uint64_t cookie) {
    // The retained cookie allows a short wait across UIM rechecks. It
    // cannot authorize a bind without a current, registered NAS owner.
    if (mnRoute(sub) || uint32_t(cookie)) return true;
    return sub==1 && __atomic_load_n(&native_xigua_nas_starting,__ATOMIC_ACQUIRE);
}
static void mnFinishBinds() {
    if (!bb_nas_state.waitingCount) return;
    const auto now=bb_now_ms();
    const auto *peer=cbq_server_find(&bb_qmux,kNasService);
    for (unsigned i=0;i<CBQ_MAX_CLIENTS && bb_nas_state.waitingCount;++i) {
        const auto w=bb_nas_state.waiting[i];
        if (!w.txn) continue;
        if (!mnHostCurrent(i) || w.generation!=bb_qmux.generation[i] || w.epoch!=bb_native_control.epoch ||
            !mnBindUnavailable[i] || bb_nas_state.hosts[i].sub!=w.sub) {
            mnCancelBind(i);++native_xigua_nas_wait[3];continue;
        }
        const auto &c=bb_qmux.client[i];
        const cbq_result r={CBQ_TO_MODEM,11,w.node,w.port,CBQ_PORT_BASE+i,c.channel,kNasService,c.cid};
        const auto cookie=mnCookie(w.sub);
        const bool same=!uint32_t(w.cookie) || w.cookie==cookie;
        const bool live=same && peer && peer->node==w.node && peer->port==w.port && bb_nas_control_ready(now) &&
                        mnStarting(w.sub,cookie) && now-w.started<kNasReadTimeout;
        if (live && (!bb_nas_owner_available(w.sub,r) || !bb_nas_state.owners[w.sub].registered)) continue;
        const uint8_t bind[]={0,uint8_t(w.txn),uint8_t(w.txn>>8),uint8_t(QmNasBind),0,4,0,1,1,0,w.sub};
        mnCancelBind(i);
        if (live) {
            mnBindUnavailable[i]=false;
            if (bb_nas_relay_request(r,bind)) {
                const bool confirmed=bb_nas_state.hosts[i].explicit_bind;
                mnBindUnavailable[i]=!confirmed;
                ++native_xigua_nas_wait[confirmed?1:2];continue;
            }
            mnBindUnavailable[i]=true;
        }
        ++native_xigua_nas_wait[2];
        bb_nas_relay_answer(r,bind,kNasInformationUnavailable);
    }
}
// CommCenter can keep a NAS client open after an explicit bind to
// an empty socket. Keep only that client's notification preferences.
// Never keep a transaction or a radio sample, or replay a failed ACK.
struct MnInterest {
    uint64_t epoch;
    uint32_t node,port;
    uint8_t sub,events;
};
static MnInterest mnInterest[CBQ_MAX_CLIENTS];
static void mnRememberEvents(unsigned slot,const cbq_result &r,const uint8_t *p) {
    auto &q=mnInterest[slot];
    if (!q.epoch || q.epoch!=bb_native_control.epoch || q.node!=r.node || q.port!=r.port ||
        !cbd_rd16(p+1) || cbd_rd16(p+3)!=kNasRegisterEvents) return;
    constexpr unsigned tags[]={kNasRegisterSignal,kNasRegisterSystem,kNasRegisterServing,
                               kNasRegisterOperatorName,XIGUA_NAS_REG_IMS_PREF_TLV};
    unsigned events=q.events,seen=0;
    for (unsigned at=7;at<r.len;) {
        const unsigned len=cbd_rd16(p+at+1);
        for (unsigned j=0;j<5;++j) if (p[at]==tags[j]) {
            const unsigned bit=1u<<j;
            if ((seen&bit) || len!=1 || p[at+3]>1) return;
            seen|=bit;
            events=p[at+3]?events|bit:events&~bit;
        }
        at+=3+len;
    }
    q.events=uint8_t(events);
}
static void mnResumeEvents() {
    const auto now=bb_now_ms();
    for (unsigned slot=0;slot<bb_qmux.modem_slots && slot<CBQ_MAX_CLIENTS;++slot) {
        auto &q=mnInterest[slot];
        if (!q.epoch) continue;
        auto &h=bb_nas_state.hosts[slot];
        if (!mnHostCurrent(slot) || q.epoch!=bb_native_control.epoch ||
            !mnBindUnavailable[slot] || h.sub!=q.sub) {q={};continue;}
        if (bb_nas_state.waiting[slot].txn || !(native_xigua_carrier[3]&(1u<<q.sub))) continue;
        const auto cookie=mnCookie(q.sub);
        auto &o=bb_nas_state.owners[q.sub];
        if (!(cookie>>32) || uint32_t(cookie)!=0x101u*(q.sub+1) ||
            uint32_t(cookie)!=mnRoute(q.sub) || !bb_nas_owner_active(q.sub) ||
            !o.registered || q.node!=o.client.node || q.port!=o.client.port) continue;
        const unsigned phys=mnAliasAllowed()?1u:q.sub;
        h.sub=uint8_t(phys);
        h.explicit_bind=true;
        h.requests_logical_primary=q.sub==0;
        h.bound_secondary=phys==1;
        bb_nas_client_sub[slot]=uint8_t(phys);
        mnCount(phys,9);
        h.signal_client=h.signal_proxied=bool(q.events&1);
        h.subscribed=bool(q.events&2);h.serving_subscribed=bool(q.events&4);
        h.operator_name_subscribed=bool(q.events&8);h.ims_pref_subscribed=bool(q.events&16);
        h.system_delivered=h.signal_delivered=h.serving_delivered=0;
        h.operator_name_delivered=h.ims_pref_delivered=0;
        mnBindUnavailable[slot]=false;
        const bool need_sys=(q.events&2) && (!o.system_size || now-o.system_time>kNasIndicationFresh);
        const bool need_sig=(q.events&1) && (!o.signal_size || now-o.signal_time>kNasIndicationFresh);
        if (need_sys || need_sig) {
            if (need_sig && !need_sys) o.signal_due=true;
            if (!o.pending && !o.opname_pending && !o.signal_pending && !o.register_pending) {
                if (need_sys && (o.signal_due || (o.plmn_valid && !o.opname_queried)) && o.plmn_valid)
                    mnPresentation[q.sub].refreshSystem=true;
                o.due=now;
            } else if (need_sys && !o.pending && o.plmn_valid) {
                mnPresentation[q.sub].refreshSystem=true;
            }
        }
        q={};
    }
}
static bool marbleNasHost(const cbq_result &r,const uint8_t *sdu) {
    if (r.service!=kNasService || !native_xigua_nas2[0]) return false;
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if (!mnStorage || slot>=bb_qmux.modem_slots || r.channel>=CBQ_CHANNELS || !sdu || r.len<7 ||
        sdu[0]!=0 || cbd_rd16(sdu+5)!=r.len-7 || !cbd_sdu_ok(sdu,r.len)) return true;
    const auto &c=bb_qmux.client[slot];
    if (!c.used || c.cid!=r.cid || c.channel!=r.channel || c.service!=r.service) return true;
    if (!mnHostCurrent(slot)) {
        mnCancelBind(slot);
        bb_nas_state.hosts[slot]={};
        mnInterest[slot]={};
        mnGeneration[slot]=bb_qmux.generation[slot];
        mnBindUnavailable[slot]=false;
    }
    auto &host=bb_nas_state.hosts[slot];
    const auto message=cbd_rd16(sdu+3);
    if (message==XIGUA_NAS_IMS_CALL_STATE) {
        uint32_t status=0;uint64_t type=0;
        const bool parsed=xigua_nas_call_state_parse(sdu,r.len,&status,&type);
        if (parsed && type==1 && (status<=2 || status==4))
            ++native_xigua_call_nas[host.sub==1][status==4?3:status];
    }
    if (message==kNasGetSignal) ++native_xigua_signal_routes[host.sub==1][0];
    if (message==QmNasBind && r.len==11 && sdu[7]==1 && cbd_rd16(sdu+8)==1 &&
        sdu[10]<2 && cbd_rd16(sdu+1)) {
        // Remember an explicit selection even if its socket is empty. A
        // rejected secondary bind must never inherit primary radio samples.
        const unsigned sub=sdu[10];
        if (host.sub!=sub) mnPresented[slot]={};
        auto &w=bb_nas_state.waiting[slot];
        if (w.txn) {
            if (sub==w.sub && w.txn==cbd_rd16(sdu+1) && w.epoch==bb_native_control.epoch &&
                w.node==r.node && w.port==r.port) return true;
            // Finish the outstanding operation before processing a new bind.
            const uint8_t old[]={0,uint8_t(w.txn),uint8_t(w.txn>>8),uint8_t(QmNasBind),0,4,0,1,1,0,w.sub};
            if (w.epoch==bb_native_control.epoch && w.generation==bb_qmux.generation[slot])
                bb_nas_relay_answer(r,old,kNasInformationUnavailable);
            mnCancelBind(slot);++native_xigua_nas_wait[4];
        }
        const auto cookie=mnCookie(sub);
        const bool missing=!bb_nas_control_ready(bb_now_ms()) || !bb_nas_owner_available(sub,r) ||
                           !bb_nas_state.owners[sub].registered;
        if (missing || host.sub!=sub) {
            mnFinishRelays(slot);
            host={};host.sub=uint8_t(sub);
        }
        auto &interest=mnInterest[slot];
        if (!missing) interest={};
        else if (interest.epoch!=bb_native_control.epoch || interest.sub!=sub ||
                 interest.node!=r.node || interest.port!=r.port)
            interest={bb_native_control.epoch,r.node,r.port,uint8_t(sub),0};
        mnBindUnavailable[slot]=missing;
        if (missing && mnStarting(sub,cookie) && bb_nas_control_ready(bb_now_ms())) {
            w={bb_native_control.epoch,cookie,bb_qmux.generation[slot],bb_now_ms(),r.node,r.port,
               cbd_rd16(sdu+1),uint8_t(sub)};
            ++bb_nas_state.waitingCount;++native_xigua_nas_wait[0];return true;
        }
        if (missing) ++native_xigua_signal_ui[4+sub];
    } else if (mnBindUnavailable[slot]) {
        mnRememberEvents(slot,r,sdu);
        ++native_xigua_signal_ui[6+host.sub];
        bb_nas_relay_answer(r,sdu,kNasInformationUnavailable);
        return true;
    } else if (message==kNasGetSignal && r.len==7 && cbd_rd16(sdu+1) &&
               bb_nas_owner_available(host.sub,r)) {
        // CommCenterNasState::bb_nas_state_request also treats a 0x4f reader
        // as a signal client, even without an earlier 0x19 subscription.
        ++native_xigua_signal_ui[host.sub];
        if (!host.signal_client) ++native_xigua_signal_ui[2+host.sub];
        host.signal_client=true;
    }
    // No fallback to a modem-default (potentially wrong SIM) client.
    if (!bb_nas_relay_request(r,sdu)) bb_nas_relay_answer(r,sdu,kNasInformationUnavailable);
    return true;
}
static void marbleNasPoll() {
    if (!mnStorage || !native_xigua_nas2[0]) return;
    mnWithdrawEmpty();
    bb_nas_state_poll();
    mnFinishBinds();
    mnResumeEvents();
    bb_nas_ack_consumers();
}
static void marbleNasServiceGone(uint32_t service,uint32_t node,uint32_t port) {
    if (service!=kNasService || !mnStorage || !native_xigua_nas2[0]) return;
    for (auto &s:mnPresented) if (s.node==node && s.port==port) s={};
    for (auto &q:mnInterest) if (q.node==node && q.port==port) q={};
    for (unsigned i=0;i<2;++i) {
        auto &o=bb_nas_state.owners[i];
        if (o.client.local_port && o.client.node==node && o.client.port==port) bb_nas_owner_release(i);
    }
}
