/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* bb_lock protects the pending reads. Each entry belongs to one wire port. */
namespace {
constexpr uint16_t kSignalBindTxn=0xfffe;
constexpr uint32_t kNas=3, kNasBind=0x45, kNasSignalInfo=0x4f;
constexpr uint32_t kSignalBindTimeoutMs=3000, kInformationUnavailable=74;
#ifndef XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
#define XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING 0
#endif
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
constexpr unsigned kNasHeldBytes=128;
#else
constexpr unsigned kNasHeldBytes=7;
#endif

struct BbSignalBinding {
    uint32_t node,peer,start;
    struct { uint8_t bytes,body[kNasHeldBytes]; } requests[4];
    uint8_t count,issued,explicit_bind,verified;
};
BbSignalBinding bb_signal_binding[XIGUA_BB_QRTR_LIFETIME_PORTS];
unsigned bb_signal_pending,bb_signal_reports;

void bb_signal_unavailable(const cbq_result &r,const uint8_t *request){
    const uint32_t n=cbq_private_answer(request,r.service,r.cid,kInformationUnavailable,
                                       nullptr,0,bb_out,sizeof bb_out);
    if(n)bb_push(r.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
}

void bb_signal_finish(unsigned slot,bool bound){
    auto &state=bb_signal_binding[slot];
    const auto &client=bb_qmux.client[slot];
    if(!state.count)return;
    const cbq_server *server=cbq_server_find(&bb_qmux,kNas);
    const uint32_t local=CBQ_PORT_BASE+slot;
    if(client.used&&client.service==kNas){
        const cbq_result r={CBQ_TO_MODEM,7,state.node,state.peer,local,client.channel,client.service,client.cid};
        const bool same_peer=server&&server->node==state.node&&server->port==state.peer;
        state.verified=bound&&same_peer&&bb_xigua_alias_allowed();
        for(unsigned i=0;i<state.count;++i){
            const auto &request=state.requests[i];
            if(!state.verified||!bb_queue_tx(local,state.node,state.peer,request.body,request.bytes))
                bb_signal_unavailable(r,request.body);
        }
    }
    state.count=0;
    --bb_signal_pending;
}

bool bb_signal_needs_binding(const cbq_result &r,const uint8_t *sdu,unsigned msg){
    if(msg==kNasSignalInfo&&r.len==7&&!cbd_rd16(sdu+5))return true;
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
    if(msg==0x4d&&r.len==7&&!cbd_rd16(sdu+5))return true;
    if(msg==3&&r.len<=kNasHeldBytes&&cbd_rd16(sdu+5)==r.len-7&&cbd_sdu_ok(sdu,r.len)){
        unsigned bytes=0;
        const uint8_t *info=cbd_find(sdu,r.len,0x18,&bytes);
        return info&&bytes==1&&*info==1;
    }
#endif
    return false;
}

bool bb_signal_request(const cbq_result &r,const uint8_t *sdu){
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=kNas||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||r.len<7)return false;
    auto &state=bb_signal_binding[slot];
    const unsigned msg=cbd_rd16(sdu+3),txn=cbd_rd16(sdu+1);
    if(msg==kNasBind){
        if(state.issued&&txn==kSignalBindTxn){bb_signal_unavailable(r,sdu);return true;}
        unsigned bytes=0;
        const uint8_t *subscription=cbd_find(sdu,r.len,1,&bytes);
        if (!subscription||bytes!=1||*subscription>1) return false;
        state.explicit_bind=1;
        bb_signal_finish(slot,false);
        return false;
    }
    if(!bb_signal_needs_binding(r,sdu,msg)||state.explicit_bind||
       !bb_xigua_alias_allowed())return false;
    if(state.count&&(state.node!=r.node||state.peer!=r.port)){
        bb_signal_finish(slot,false);
        return false;
    }
    if(!state.count){
        if(state.issued){
#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
            if(!state.verified||state.node!=r.node||state.peer!=r.port){
                bb_signal_unavailable(r,sdu);
                return true;
            }
#endif
            return false;
        }
        uint8_t bind[]={0,0,0,kNasBind,0,4,0,1,1,0,1};
        cbq_wr16(bind+1,kSignalBindTxn);
        if(!bb_queue_tx(r.local_port,r.node,r.port,bind,sizeof bind))return false;
        state.issued=1;
        state.node=r.node;
        state.peer=r.port;
        state.start=bb_now_ms();
        ++bb_signal_pending;
    }
    for(unsigned i=0;i<state.count;++i)if(cbd_rd16(state.requests[i].body+1)==txn)return true;
    if(state.count==sizeof state.requests/sizeof state.requests[0]){
        bb_signal_unavailable(r,sdu);
        return true;
    }
    auto &request=state.requests[state.count++];
    request.bytes=(uint8_t)r.len;
    memcpy(request.body,sdu,r.len);
    return true;
}

bool bb_signal_reply(const cbq_result &r,uint32_t node,uint32_t peer,const uint8_t *sdu,uint32_t size){
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    if(r.service!=kNas||slot>=XIGUA_BB_QRTR_LIFETIME_PORTS||size<7||sdu[0]!=2||
       cbd_rd16(sdu+1)!=kSignalBindTxn||cbd_rd16(sdu+3)!=kNasBind)return false;
    auto &state=bb_signal_binding[slot];
    if(!state.issued)return false;
    if(state.count&&state.node==node&&state.peer==peer){
        const bool result=size==14&&cbd_rd16(sdu+5)==7&&sdu[7]==2&&cbd_rd16(sdu+8)==4;
        unsigned error=result?cbd_rd16(sdu+12):kInformationUnavailable;
        if(result&&cbd_rd16(sdu+10)&&!error)error=kInformationUnavailable;
        if(bb_signal_reports++<16)
            printf("XIGUA baseband signal bind: cid=%u error=%u reads=%u\n",r.cid,error,state.count);
        bb_signal_finish(slot,!error);
    }
    return true;
}

void bb_signal_expire(){
    if(!bb_signal_pending)return;
    const uint32_t now=bb_now_ms();
    for(unsigned slot=0;slot<bb_qmux.modem_slots;++slot){
        const auto &state=bb_signal_binding[slot];
        if(state.count&&(!bb_qmux.client[slot].used||now-state.start>=kSignalBindTimeoutMs))
            bb_signal_finish(slot,false);
    }
}

#if XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING
void bb_nas_registration_observe(const cbq_result &r,const uint8_t *sdu,unsigned bytes)
{
    if(r.service!=kNas||bytes<7||cbd_rd16(sdu+5)!=bytes-7||!cbd_sdu_ok(sdu,bytes))return;
    const unsigned message=cbd_rd16(sdu+3);
    if(!((message==0x4d&&sdu[0]==2&&!cbd_error(sdu,bytes))||(message==0x4e&&sdu[0]==4)))return;
    static unsigned reports;
    if(reports++>=16)return;
    unsigned lte_bytes=0,nr_bytes=0,domain_bytes=0;
    const uint8_t *lte=cbd_find(sdu,bytes,0x14,&lte_bytes);
    const uint8_t *nr=cbd_find(sdu,bytes,0x4a,&nr_bytes);
    const uint8_t *domain=cbd_find(sdu,bytes,0x19,&domain_bytes);
    printf("XIGUA baseband NAS system: cid=%u type=%u lte=%u nr=%u domain=%u\n",
           r.cid,sdu[0],lte&&lte_bytes==3?lte[0]:255u,nr&&nr_bytes==3?nr[0]:255u,
           domain&&domain_bytes>=29&&domain[0]==1?domain[1]:255u);
}
#endif
}

extern "C" const uint32_t xigua_commcenter_signal_binding_version=1+XIGUA_COMMCENTER_NAS_REGISTRATION_BINDING;
