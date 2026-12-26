// SPDX-License-Identifier: BSD-2-Clause-Patent
// SM7475 glue for the unmodified types and message handling in xigua's
// CommCenterNasState. All access except the route mailbox is under bb_lock.
static struct {
    unsigned registration, cs_attach, ps_attach, registered;
} mnServing[2];
static uint32_t mnGeneration[CBQ_MAX_CLIENTS];
static uint32_t mnSystemTime[2],mnSignalTime[2][2];
// AP activation and IMS registration can both follow the first PLMN
// indication. Track transitions per physical owner, never by QMUX port.
static struct {
    bool voice,provisioned,refreshSystem,refreshName;
    uint32_t nameAfter;
    unsigned lateNames;
} mnPresentation[2];
static bool mnAliasAllowed() { return false; }
static volatile int32_t *mnStats(unsigned sub) {
    return sub ? native_xigua_nas2 : native_xigua_nas;
}
static void mnCount(unsigned sub,unsigned index) {
    auto *p=native_xigua_nas_routes[sub]+index;
    *p=*p+1;
}
static uint32_t mnRoute(unsigned sub) {
    return unsigned(__atomic_load_n(native_xigua_nas_routes[sub],__ATOMIC_ACQUIRE));
}
static bool mnOwns(const NasSubOwner &o) {
    const unsigned slot=o.client.local_port-CBQ_PORT_BASE;
    if (slot>=bb_qmux.modem_slots || bb_qmux.generation[slot]!=o.owner_generation) return false;
    const auto &c=bb_qmux.client[slot];
    return c.used && c.channel==CBQ_INTERNAL && c.service==kNasService;
}
static bool mnCurrent(unsigned sub,const NasSubOwner &o) {
    return o.route && o.route==mnRoute(sub) && o.client.sub==sub && mnOwns(o);
}
static bool mnHostCurrent(unsigned slot) {
    return slot<bb_qmux.modem_slots && mnGeneration[slot]==bb_qmux.generation[slot] &&
        bb_qmux.client[slot].used && bb_qmux.client[slot].service==kNasService &&
        bb_qmux.client[slot].channel<CBQ_CHANNELS;
}
// A single Apple QMUX transport may carry both physical slots. Track
// local answers by the current binding, without retaining any client ID,
// transaction ID, signal payload or subscriber identity.
static void mnSignalAnswer(const cbq_result &r,const uint8_t *q,unsigned error) {
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if (!mnStorage || !mnHostCurrent(slot) || r.len<7 || !q) return;
    const auto &host=bb_nas_state.hosts[slot];
    auto *d=native_xigua_signal_routes[host.sub==1];
    const unsigned msg=cbd_rd16(q+3);
    if (msg==kNasGetSignal) {
        if (error) ++d[mnBindUnavailable[slot]?1:2];
    } else if (msg==kNasRegisterEvents) {
        unsigned len=0;
        const auto *flag=cbd_find(q,r.len,kNasRegisterSignal,&len);
        const bool signal=flag && len==1 && *flag<=1;
        if (!error) ++d[3];
        else if (mnBindUnavailable[slot]) ++d[4];
        else if (error==CBQ_ERR_NOT_SUPPORTED) ++d[5];
        else ++d[6];
        if (signal) ++d[error?9:(*flag?7:8)];
    } else if (msg==0x6c && error) ++d[10];
    else if (msg==QmNasBind && !error) ++d[11];
}
static bool mnRelayCurrent(const NasRelay &e) {
    return mnHostCurrent(e.slot) && e.generation==mnGeneration[e.slot] &&
        bb_nas_state.hosts[e.slot].sub==e.sub;
}
static bool mnExpected(const NasSubOwner &o,unsigned msg) {
    return (msg==QmNasBind && o.client.pending) || (msg==kNasRegisterEvents && o.register_pending) ||
        (msg==kNasGetPlmnName && o.opname_pending) || (msg==QmNasSystemInfo && o.pending) ||
        (msg==kNasGetSignal && o.signal_pending);
}
static void mnClear(unsigned sub) {
    auto *v=mnStats(sub);
    auto *r=native_xigua_nas_routes[sub];
    mnServing[sub]={};
    v[3]=0;
    for (unsigned i=4;i<=8;++i) v[i]=-1;
    v[9]=v[10]=v[11]=v[14]=0;
    v[13]=-1;
    r[3]=r[4]=r[5]=r[6]=0;
    mnPresentation[sub]={};
    mnSystemTime[sub]=mnSignalTime[sub][0]=mnSignalTime[sub][1]=0;
    auto *voice=sub?native_xigua_voice2:native_xigua_voice;
    for (unsigned i=30;i<=35;++i) voice[i]=0;
    mnCount(sub,11);
}
static bool mnQueue(unsigned sub,unsigned local,unsigned node,unsigned port,const uint8_t *p,unsigned bytes) {
    if (!mnCurrent(sub,bb_nas_state.owners[sub]) || !bb_queue_tx(local,node,port,p,bytes)) return false;
    auto *v=mnStats(sub);
    v[1]=v[1]+1;
    if (cbd_rd16(p+3)==QmNasBind) { mnCount(sub,1); native_xigua_nas_routes[sub][2]=-1; }
    return true;
}
static void mnNoService(unsigned sub,NasSubOwner &o) {
    auto *v=mnStats(sub);
    o.signal_size=o.operator_name_size=o.ims_pref_size=o.serving_size=0;
    o.ims_pref={}; o.plmn_valid=false; o.opname_queried=false;
    mnPresentation[sub]={};
    mnServing[sub]={}; v[9]=v[10]=v[11]=v[14]=0;
}
static void mnSystem(unsigned sub,NasSubOwner &o,const uint8_t *p,unsigned n,bool ind) {
    auto *v=mnStats(sub);
    if (!ind) v[7]=v[8]=-1;
    for (unsigned rat=0;rat<2;++rat) {
        unsigned len=0;
        const auto *st=cbd_find(p,n,rat?(ind?0x4c:0x4a):0x14,&len);
        if (st && len==3) v[7+rat]=st[0];
        if (v[7+rat]!=2) v[10+rat]=0;
    }
    mnSystemTime[sub]=bb_now_ms();
    if (v[7]!=2 && v[8]!=2) mnNoService(sub,o);
}
// Refresh from an actual 0x4f on devices that do not emit an initial 0x51.
// Only signal fields present in this response enter the native indication.
unsigned bb_nas_publish_indication(unsigned sub,const uint8_t *sdu,unsigned bytes);
static void mnSignal(unsigned sub,NasSubOwner &o,const uint8_t *p,unsigned n,uint32_t now,bool ind) {
    auto *v=mnStats(sub);
    if (!ind && cbd_error(p,n)) return;
    uint8_t signal[40]={4,1,0,kNasSignalIndication,0,0,0};
    unsigned used=7;
    for (unsigned rat=0;rat<2;++rat) {
        const unsigned t=rat?kNasNrSignalTlv:kNasLteSignalTlv;
        unsigned len=0;
        const auto *val=cbd_find(p,n,t,&len);
        if (!val || !xigua_nas_signal_field_valid(t,val,len) || v[7+rat]!=2) continue;
        v[10+rat]=int16_t(cbd_rd16(val+(rat?0:2)));
        mnSignalTime[sub][rat]=now;
        used+=cbd_tlv(signal+used,sizeof signal-used,t,val,len);
        // Keep the same genuine NR RSRQ as xigua's 0x4f answer.
        if (rat) {
            unsigned bytes=0;
            const auto *rsrq=cbd_find(p,n,0x18,&bytes);
            if (rsrq && bytes==2) used+=cbd_tlv(signal+used,sizeof signal-used,0x18,rsrq,bytes);
        }
    }
    if (ind || used==7) return;
    cbq_wr16(signal+5,used-7);
    if (!xigua_nas_control_indication_valid(signal,used)) return;
    memcpy(o.signal_indication,signal,used);
    o.signal_size=used; o.signal_time=now;
    if (!++o.signal_sequence) ++o.signal_sequence;
    bb_nas_publish_indication(sub,o.signal_indication,used);
}
// Request an immediate real system snapshot on IMS transitions. Once
// CommCenter has consumed the new service state, ask MPSS for this PLMN's
// name again. Reuse xigua's 0x44 -> 0x40 path, including its retry limits.
static void mnUpdatePresentation(unsigned sub,NasSubOwner &o,uint32_t now) {
    auto &s=mnPresentation[sub];
    if (!o.plmn_valid) { s={};return; }
    const bool provisioned=(native_xigua_carrier[3] & (1u<<sub))!=0;
    const bool voice=o.ims_pref.nr_service && o.ims_pref.nr_vops && mtCellularVoice(sub,now);
    if (voice!=s.voice || provisioned!=s.provisioned) {
        if (voice!=s.voice) s.refreshSystem=true;
        s.voice=voice;s.provisioned=provisioned;
        s.refreshName=provisioned;
        s.nameAfter=now+1000;
        // 24B119 can rebuild its registration cache after both IMS clients
        // have connected. Ask the same current NAS owner for the network
        // name twice more. Never revive an old PLMN or an unbound line.
        s.lateNames=voice && provisioned ? 2 : 0;
    }
    if (o.pending || o.opname_pending || o.signal_pending || o.signal_due || o.register_pending) return;
    if (s.refreshSystem) {
        s.refreshSystem=false;
        o.due=now;
    } else if (s.refreshName && int32_t(now-s.nameAfter)>=0) {
        s.refreshName=false;
        if (s.lateNames && provisioned && voice) {
            s.nameAfter=now+(s.lateNames==2 ? 12000u : 28000u);
            --s.lateNames;
            s.refreshName=true;
        }
        o.opname_attempts=0;
        o.opname_queried=false;
        o.due=now;
    }
}
static void mnRefresh(uint32_t now) {
    for (unsigned sub=0;sub<2;++sub) {
        auto &o=bb_nas_state.owners[sub];
        auto *v=mnStats(sub);
        auto *r=native_xigua_nas_routes[sub];
        const bool active=mnCurrent(sub,o) && o.client.bound && o.epoch==bb_native_control.epoch;
        r[3]=active;
        v[3]=r[4]=active && o.registered;
        if (!v[3]) continue;
        if (now-mnSystemTime[sub]>2*kNasRefresh) {
            v[7]=v[8]=-1;
            mnNoService(sub,o);
            o.system_size=0;
        }
        mnUpdatePresentation(sub,o,now);
        v[9]=o.plmn_valid;v[14]=o.plmn_valid && o.operator_name_size>7;
        unsigned mask=0;
        for (unsigned i=0;i<2;++i) {
            if (now-mnSignalTime[sub][i]>2*kNasRefresh || v[7+i]!=2) v[10+i]=0;
            if (v[10+i]<0) mask|=1u<<i;
        }
        r[5]=mask; r[6]=o.ims_pref.radio_if;
        auto *q=sub?native_xigua_voice2:native_xigua_voice;
        if (q[0]) {
            const auto &ims=o.ims_pref;
            q[30]=ims.valid; q[31]=ims.lte_service; q[32]=ims.lte_vops;
            q[33]=ims.nr_service; q[34]=ims.nr_vops; q[35]=ims.radio_if;
        }
    }
}
