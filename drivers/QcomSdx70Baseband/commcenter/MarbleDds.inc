// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from xigua cba129f CommCenterDdsSelection.inc. No slot aliasing.
// CommCenter owns SET and its replies. Our private client issues only GET.
// All accesses serialized by bb_lock except the MPSS socket generation.
extern "C" {
extern volatile uint32_t native_xigua_dds[24],native_xigua_call_ui[16];
extern volatile uint64_t native_xigua_socket_cookie[2];
extern volatile int32_t native_xigua_nas2[16];
}
namespace {
constexpr unsigned mdService=0x2a,mdSet=0x4e,mdGet=0x4f,mdCurrent=0x50;
struct MdState {
    uint64_t epoch,cookie,requestedCookie;
    unsigned local,node,peer,generation,deadline,next,validUntil;
    unsigned host,hostGeneration,hostDeadline,requested,current;
    uint16_t txn,hostTxn;
    bool ack,ind;
};
static MdState md;
static uint16_t mdSequence;
static bool mdReleased(const QmWdsSession &s,bool switching) {
    if (s.handle || s.ready || s.pending || s.uncertain || s.started || s.failed) return false;
    if (s.phase==QmWdsSessionClosed) return s.stop_attempted && s.stopped;
    // A change during bind/profile lookup can precede the first Start.
    return switching && !s.stop_attempted && s.phase>=QmWdsSessionMux &&
        s.phase<=QmWdsSessionStart && s.message!=QmWdsStart;
}
static bool mdBusy() {
    return mtLineBusy(mtTable) || mtLineBusy(mtSecondary) ||
        native_xigua_call_ui[11] || native_xigua_call_ui[12];
}
static uint64_t mdCookie(unsigned sub) {
    if (sub!=1 && sub!=2) return 0;
    const auto c=__atomic_load_n(native_xigua_socket_cookie+sub-1,__ATOMIC_ACQUIRE);
    const auto *u=native_xigua_uim+5+(sub-1)*3;
    return c>>32 && uint32_t(c)==0x101u*sub && u[0]==1 && u[1]==2 && u[2]==7 ? c:0;
}
static bool mdReady(unsigned sub) {
    if (!mdCookie(sub) || mtRoute(sub-1)!=0x101u*sub) return false;
    const auto *nas=sub==1?native_xigua_nas:native_xigua_nas2;
    return nas[3] && !nas[5] && (nas[7]==2 || nas[8]==2);
}
static bool mdOwns(unsigned local,unsigned generation,bool internal) {
    const unsigned i=local-CBQ_PORT_BASE;
    if (i>=bb_qmux.modem_slots || bb_qmux.generation[i]!=generation) return false;
    const auto &c=bb_qmux.client[i];
    return c.used && c.service==mdService && (c.channel==CBQ_INTERNAL)==internal;
}
static unsigned mdTarget(unsigned now) {
    if (!native_xigua_dds[0]) return 1;
    if (!md.current || md.requested || md.epoch!=bb_native_control.epoch ||
        int32_t(now-md.validUntil)>=0 || !md.cookie || md.cookie!=mdCookie(md.current) ||
        !mdReady(md.current) || !mdOwns(md.local,md.generation,true)) return 0;
    return md.current;
}
static void mdRefresh() {
    md.next=md.deadline=md.validUntil=0;
    native_xigua_dds[4]=0;
}
static void mdFinish(unsigned error) {
    auto *v=native_xigua_dds;
    if (!error) ++v[12];
    v[13]=error;v[9]=md.requested=0;mdRefresh();
}
static bool mdHost(const cbq_result &r,const uint8_t *p) {
    auto *v=native_xigua_dds;
    if (!v[0] || r.service!=mdService || r.len<7 || p[0] || cbd_rd16(p+3)!=mdSet) return false;
    ++v[6];
    const auto *field=mwds_unique(p,r.len)?mwds_field(p,r.len,1,4):nullptr;
    const unsigned sub=field?cbd_rd32(field):0,slot=r.local_port-CBQ_PORT_BASE;
    const auto cookie=mdCookie(sub);
    const unsigned now=bb_now_ms();
    if (cookie && !md.requested && !mdBusy() && slot<bb_qmux.modem_slots &&
        md.epoch==bb_native_control.epoch && md.node==r.node && md.peer==r.port &&
        mdOwns(md.local,md.generation,true) && bb_cellular_has_time(now,kWdsSetupLeadMs)) {
        uint8_t req[21];
        const auto txn=cbd_rd16(p+1);
        cbd_request(req,txn,mdSet,14);
        cbd_tlv_u32(req+7,14,1,sub);
        cbd_tlv_u32(req+14,7,0x10,1); // temporary, even if host omitted type
        if (bb_queue_tx(r.local_port,r.node,r.port,req,sizeof req)) {
            md.host=r.local_port;md.hostGeneration=bb_qmux.generation[slot];
            md.hostTxn=txn;md.hostDeadline=now+15000;md.requestedCookie=cookie;
            md.ack=md.ind=false;mdRefresh();
            ++v[7];v[8]=v[9]=md.requested=sub;v[10]=v[11]=v[13]=0;
            return true;
        }
    }
    ++v[14];
    const auto n=cbq_private_answer(p,r.service,r.cid,CBQ_ERR_NOT_SUPPORTED,nullptr,0,bb_out,sizeof bb_out);
    if (n) bb_push(r.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
    return true;
}
static void mdObserve(const cbq_result &r,unsigned peer,const uint8_t *p,unsigned n) {
    if (!native_xigua_dds[0] || r.service!=mdService || r.node!=md.node || peer!=md.peer ||
        md.epoch!=bb_native_control.epoch || !mwds_unique(p,n)) return;
    const unsigned msg=cbd_rd16(p+3);
    auto *v=native_xigua_dds;
    if (msg==mdCurrent && p[0]==4) {
        const auto *f=mwds_field(p,n,1,4);
        if (f && (cbd_rd32(f)==1 || cbd_rd32(f)==2)) { ++v[15];v[16]=cbd_rd32(f);mdRefresh(); }
        return;
    }
    if (!md.requested || msg!=mdSet || r.local_port!=md.host ||
        !mdOwns(md.host,md.hostGeneration,false) || int32_t(bb_now_ms()-md.hostDeadline)>=0) return;
    if (p[0]==2 && cbd_rd16(p+1)==md.hostTxn) {
        const auto *f=mwds_field(p,n,2,4);
        if (!f || cbd_rd32(f)) {mdFinish(f?cbd_rd16(f+2):EPROTO);return;}
        md.ack=true;v[10]=1;
    } else if (p[0]==4) {
        const auto *f=mwds_field(p,n,1,4);
        if (!f || cbd_rd32(f)) {mdFinish(EPROTO);return;}
        md.ind=true;v[11]=1;
    }
    if (md.ack && md.ind) mdRefresh();
}
static bool mdReply(const cbq_result &r,unsigned peer,const uint8_t *p,unsigned n) {
    if (!native_xigua_dds[0] || r.service!=mdService || r.local_port!=md.local) return false;
    const unsigned now=bb_now_ms();
    if (!md.deadline || int32_t(now-md.deadline)>=0 || md.epoch!=bb_native_control.epoch ||
        r.node!=md.node || peer!=md.peer || !mdOwns(md.local,md.generation,true) ||
        n<7 || p[0]!=2 || cbd_rd16(p+1)!=md.txn || cbd_rd16(p+3)!=mdGet) return true;
    auto *v=native_xigua_dds;
    md.deadline=0;md.next=now+1500;
    const auto *result=mwds_unique(p,n)?mwds_field(p,n,2,4):nullptr;
    if (!result || cbd_rd32(result)) {v[5]=result?cbd_rd16(result+2):EPROTO;return true;}
    const auto *f=mwds_field(p,n,0x10,4),*type=mwds_field(p,n,0x11,4);
    const unsigned sub=f?cbd_rd32(f):0;
    if ((sub!=1 && sub!=2) || (type && cbd_rd32(type)>1)) {v[5]=EPROTO;return true;}
    ++v[2];v[3]=sub;v[5]=0;v[17]=type?1+cbd_rd32(type):0;
    const auto cookie=mdCookie(sub);
    if (!cookie) return true;
    if (md.requested) {
        if (!md.ack || !md.ind || sub!=md.requested || cookie!=md.requestedCookie ||
            !mdOwns(md.host,md.hostGeneration,false) || int32_t(now-md.hostDeadline)>=0) return true;
        mdFinish(0);
    }
    md.current=sub;md.cookie=cookie;md.validUntil=now+25000;md.next=now+10000;
    return true;
}
static void mdPoll(unsigned now,bool admitted) {
    auto *v=native_xigua_dds;
    if (!v[0]) return;
    const auto *peer=cbq_server_find(&bb_qmux,mdService);
    if (md.local && (!peer || md.node!=peer->node || md.peer!=peer->port ||
        md.epoch!=bb_native_control.epoch || !mdOwns(md.local,md.generation,true))) {
        if (mdOwns(md.local,md.generation,true)) cbq_client_free(&bb_qmux,md.local-CBQ_PORT_BASE);
        md={};v[4]=v[9]=0;v[5]=ECONNRESET;
    }
    if (!peer || !admitted) {v[4]=0;return;}
    if (!md.local) {
        const int slot=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,mdService);
        if (slot<0) {v[5]=ENOSPC;return;}
        md.local=CBQ_PORT_BASE+slot;md.generation=bb_qmux.generation[slot];
        md.node=peer->node;md.peer=peer->port;md.epoch=bb_native_control.epoch;
    }
    if (md.requested && (int32_t(now-md.hostDeadline)>=0 ||
        !mdOwns(md.host,md.hostGeneration,false) || mdCookie(md.requested)!=md.requestedCookie))
        mdFinish(ETIMEDOUT);
    v[4]=mdTarget(now);
    if (md.requested && !(md.ack && md.ind)) return;
    if (md.deadline) {
        if (int32_t(now-md.deadline)<0) return;
        ++v[18];md.deadline=0;v[5]=ETIMEDOUT;
    }
    if (md.next && int32_t(now-md.next)<0) return;
    uint8_t req[7];
    if (!++mdSequence) ++mdSequence;
    md.txn=mdSequence;cbd_request(req,md.txn,mdGet,0);
    if (bb_queue_tx(md.local,md.node,md.peer,req,sizeof req)) {++v[1];md.deadline=now+3000;}
    else {v[5]=ENOSPC;md.next=now+1500;}
}
}
