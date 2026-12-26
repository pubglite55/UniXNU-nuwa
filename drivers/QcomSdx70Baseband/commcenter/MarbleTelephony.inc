// SPDX-License-Identifier: BSD-2-Clause-Patent
// Single owner under bb_lock. Follow the per-subscription queries and
// result fields of xigua/CommCenterTelephonyReference.inc without reading
// device IDs, SMS center or caller numbers, or rewriting host indications.
#include "MarbleTelephony.h"
extern "C" {
extern volatile int32_t native_xigua_ims[36],native_xigua_service[28];
extern volatile uint64_t marble_system_sleep[24],native_xigua_socket_cookie[2];
void marble_voice_demand(uint64_t) __attribute__((weak_import));
void marble_voice_occupied(bool) __attribute__((weak_import));
}
extern "C" { extern volatile int32_t native_xigua_voice[40],native_xigua_voice2[40],native_xigua_nas_routes[2][12]; }
extern "C" { extern volatile uint32_t native_xigua_voice_events[12],native_xigua_voice_events2[12]; }
extern "C" { extern volatile uint32_t native_xigua_progress[2][12]; }
// Cumulative counts survive VOICE rebind. No call IDs, addresses or raw TLVs.
static void mtProgress(unsigned sub,const uint8_t *p,unsigned n,int count) {
    auto *v=native_xigua_progress[sub];
    const bool ind=p[0]==4;
    if (!count) {++v[10+!ind];return;}
    const auto *a=mwds_field(p,n,ind?1:0x10,8);
    if (count!=1 || !a || a[0]!=1 || a[4]!=1) return;
    if (a[2]==5) {
        ++v[ind?1:2];
        const auto *kind=mwds_field(p,n,ind?0x12:0x13,3);
        if (kind && kind[0]==1 && kind[1]==a[1] && kind[2]<=1) ++v[6+kind[2]];
    }
    if (a[2]==8 || a[2]==9) ++v[ind?3:4];
}
static uint64_t mvSystemDemand(int);
static void mvNoteBoard(unsigned,const uint8_t *,unsigned,int);
namespace {
struct MarbleTelClient {
    uint64_t epoch,cookie;
    uint32_t node,port,deadline,next,generation,route;
    unsigned slot,kind;
    uint16_t txn;
    bool allocated,bound,pending;
    uint8_t earlyReads;
};
static XiguaVoiceCallTable mtTable,mtSecondary;
static MarbleTelClient mt[2][4];
// Keep the upstream per-subscription query table in the build, but let
// this owner schedule retries, hold subscriptions and handle VOICE.
#include "MarbleTelQueries.inc"
static constexpr unsigned mtFirst[4]={MTAReg,MTSettings,MTCalls,MTSms};
static volatile int32_t *mtStats(unsigned sub) {
    return sub?native_xigua_voice2:native_xigua_voice;
}
static volatile uint32_t *mtEventStats(unsigned sub) {
    return sub?native_xigua_voice_events2:native_xigua_voice_events;
}
static XiguaVoiceCallTable &mtCallsFor(unsigned sub) {
    return sub?mtSecondary:mtTable;
}
static unsigned mtLineRequest(unsigned sub,unsigned kind,bool bind,uint16_t txn,uint8_t *req,unsigned room) {
    if (kind>=MTCount || sub>1) return 0;
    if (kind==MTCalls || kind==MTNotify) return mtRequest(kind,bind,txn,req,room,sub);
    const auto &q=mtQueries[kind];
    const TelephonyReply op=bind?BindSubscription:
        kind==MTAReg?ReadRegistration:kind==MTAServices?ReadServices:kind==MTSettings?ReadEnabled:ReadSmsReady;
    for (const auto &query:kTelephonyQueries) {
        if (query.subscription!=sub || query.service!=q.service || query.reply!=op) continue;
        if (!txn || !req || room<14 || query.message!=(bind?q.bind:q.read)) return 0;
        const unsigned payload = query.reply != BindSubscription ? 0 : query.service == 5 ? 1 : 4;
        const uint8_t type = query.service == 0x21 ? 0x10 : 0x01;
        uint8_t request[14] = {CBQ_QMI_REQUEST, 0, 0, 0, 0, uint8_t(payload ? 3 + payload : 0), 0,
            type, uint8_t(payload), 0, query.subscription, 0, 0, 0};
        cbq_wr16(request + 1, txn);
        cbq_wr16(request + 3, query.message);
        const unsigned bytes=CBQ_SDU_HDR+request[5];
        memcpy(req,request,bytes);
        return bytes;
    }
    return 0;
}
static uint32_t mtRoute(unsigned sub) {
    if (!native_xigua_voice2[0]) return !sub && marbleRegistered()?0x101u:0u;
    const auto *r=native_xigua_nas_routes[sub];
    return r[3] && r[4]?uint32_t(__atomic_load_n(r,__ATOMIC_ACQUIRE)):0u;
}
static bool mtOwns(const MarbleTelClient &c,unsigned service) {
    if (!c.allocated || c.slot>=bb_qmux.modem_slots || c.generation!=bb_qmux.generation[c.slot]) return false;
    const auto &client=bb_qmux.client[c.slot];
    return client.used && client.channel==CBQ_INTERNAL && client.service==service;
}
static bool mtLineBusy(const XiguaVoiceCallTable &table) {
    for (const auto &entry:table.calls) {
        const auto call=xigua_voice_unpack(__atomic_load_n(&entry,__ATOMIC_ACQUIRE));
        if (call.epoch && !xigua_voice_terminal(call.state)) return true;
    }
    return false;
}
static void mtPublishVoice(int count) {
    if (marble_voice_occupied) marble_voice_occupied(mtLineBusy(mtTable) || mtLineBusy(mtSecondary));
    if (!marble_voice_demand) return;
    if (count<0) count=native_xigua_voice[24];
    marble_voice_demand(mvSystemDemand(count));
}
#include "MarbleVoiceService.inc"
static void mtClear(unsigned sub,unsigned i) {
    auto *v=mtStats(sub);
    auto *events=mtEventStats(sub);
    const unsigned first[]={15,21,24,27},end[]={21,24,27,28};
    for (unsigned j=first[i];j<end[i];++j) v[j]=-1;
    v[7+i]=-1;v[11+i]=-1;
    if (i==2) {
        v[37]=-1;v[38]=0;
        xigua_voice_calls_reset(mtCallsFor(sub));
        mvNoteBoard(sub,nullptr,0,0);
        mtPublishVoice(sub?-1:0);
        for (unsigned j=0;j<11;++j) events[j]=0;
        events[11]=events[11]+1;
    }
}
static void mtFree(unsigned sub,unsigned i,unsigned now) {
    auto &c=mt[sub][i];
    if (mtOwns(c,mtQueries[mtFirst[i]].service)) cbq_client_free(&bb_qmux,c.slot);
    const uint16_t txn=c.txn;
    c={};c.txn=txn;c.next=now+15000;
    mtClear(sub,i);
}
static void mtLinePoll(unsigned sub,unsigned now) {
    auto *v=mtStats(sub);
    if (!v[0]) return;
    const auto route=mtRoute(sub);
    const auto cookie=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
    const bool active=bb_pci_bootstage==3 && route &&
        xigua_baseband_control_context_ready(bb_native_control,now);
    v[1]=active;
    for (unsigned i=0;i<4;++i) {
        auto &c=mt[sub][i];
        const auto &q=mtQueries[mtFirst[i]];
        const auto *peer=cbq_server_find(&bb_qmux,q.service);
        if (!active || !peer || peer->version!=q.version || peer->instance ||
            (c.allocated && (c.node!=peer->node || c.port!=peer->port ||
                c.epoch!=bb_native_control.epoch || c.route!=route || c.cookie!=cookie || !mtOwns(c,q.service)))) {
            if (c.allocated) {
                // A withdrawn route is not a failed modem transaction.
                // Reopen after the new route is verified, keeping the full
                // backoff for timeouts, protocol errors and queue failures.
                mtFree(sub,i,now);
                c.next=now+500;
            }
            continue;
        }
        if (c.pending) {
            if (int32_t(now-c.deadline)>=0) {mtFree(sub,i,now);v[4]=v[4]+1;v[11+i]=ETIMEDOUT;}
            continue;
        }
        if (int32_t(now-c.next)<0) continue;
        if (c.txn==UINT16_MAX) { mtFree(sub,i,now);c.txn=0;continue; }
        if (!c.allocated) {
            int slot=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,q.service);
            if (slot<0) {c.next=now+15000;v[5]=v[5]+1;continue;}
            mtClear(sub,i);c.slot=unsigned(slot);c.generation=bb_qmux.generation[c.slot];
            c.node=peer->node;c.port=peer->port;c.epoch=bb_native_control.epoch;
            c.allocated=true;c.kind=mtFirst[i];c.route=route;c.cookie=cookie;
            if (!c.txn) c.txn=uint16_t((sub?0x4000u:0x9000u)+0x800*i);
        }
        uint8_t req[14]={};
        const auto bytes=mtLineRequest(sub,c.kind,!c.bound,++c.txn,req,sizeof req);
        if (!bytes || !bb_queue_tx(CBQ_PORT_BASE+c.slot,c.node,c.port,req,bytes)) {
            mtFree(sub,i,now);v[5]=v[5]+1;continue;
        }
        c.pending=true;c.deadline=now+3000;v[2]=v[2]+1;
        return; // One new command per line per worker tick.
    }
}
static void mtPoll() {
    const auto now=bb_now_ms();
    mtLinePoll(0,now);
    mtLinePoll(1,now);
}
static bool mtLineReply(unsigned sub,const cbq_result &r,uint32_t node,uint32_t port,const uint8_t *p,unsigned n) {
    auto *v=mtStats(sub);
    if (!v[0]) return false;
    auto &table=mtCallsFor(sub);
    auto *events=mtEventStats(sub);
    const unsigned now=bb_now_ms();
    for (unsigned i=0;i<4;++i) {
        auto &c=mt[sub][i];
        if (!c.allocated || r.local_port!=CBQ_PORT_BASE+c.slot) continue;
        if (c.epoch!=bb_native_control.epoch || c.node!=node || c.port!=port ||
            c.cookie!=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE) ||
            c.route!=mtRoute(sub) || !mtOwns(c,r.service) || r.service!=mtQueries[c.kind].service ||
            !xigua_baseband_control_context_ready(bb_native_control,now)) return true;
        if (p[0]==4 && c.bound && i==2 && cbd_rd16(p+3)==0x2e) {
            int count=0,state=0,rat=0;
            if (!mtCalls(p,n,table,count,state,rat,sub)) {
                v[24]=count;v[25]=state;v[26]=rat;v[28]=v[28]+1;
                mtProgress(sub,p,n,count);
                mvNoteBoard(sub,p,n,count);
                mtEvents(events,table,unsigned(count),unsigned(rat),sub);
                mtPublishVoice(sub?-1:count);
            } else {
                mvNoteBoard(sub,nullptr,0,0);
                mtPublishVoice(sub?-1:0);
                v[6]=v[6]+1;
                events[10]=events[10]+1;
            }
            return true;
        }
        if (!c.pending || p[0]!=2 || cbd_rd16(p+1)!=c.txn || int32_t(now-c.deadline)>=0) return true;
        const int rc=mtResponse(c.kind,!c.bound,c.txn,p,n);
        v[3]=v[3]+1;c.pending=false;
        if (!c.bound) {
            if (rc) {mtFree(sub,i,now);v[7+i]=rc;}
            else {
                c.bound=true;v[7+i]=0;c.next=now;
                if (i==2 && v[36]) c.kind=MTNotify;
            }
            return true;
        }
        if (c.kind==MTNotify) {
            v[37]=rc;v[38]=!rc;
            c.kind=MTCalls;c.next=now;
            return true;
        }
        v[11+i]=rc;
        if (rc) {mtFree(sub,i,now);v[11+i]=rc;return true;}
        switch (c.kind) {
            case MTAReg:
                v[15]=mtField(p,n,0x12);v[16]=mtField(p,n,0x14);
                v[17]=mtField(p,n,0x11,2);
                c.kind=MTAServices;c.next=now;return true;
            case MTAServices:
                v[18]=mtField(p,n,0x11);v[19]=mtField(p,n,0x14);v[20]=mtField(p,n,0x10);
                v[29]=v[29]+1;c.kind=MTAReg;break;
            case MTSettings:
                v[21]=mtField(p,n,0x11,1);v[22]=mtField(p,n,0x19,1);v[23]=mtField(p,n,0x1b,1);break;
            case MTCalls: {
                int count=-1,state=-1,rat=-1;v[13]=mtCalls(p,n,table,count,state,rat,sub);
                // A result-only reply cannot invalidate a real 0x2e snapshot.
                if (!v[13]) {
                    v[24]=count;v[25]=state;v[26]=rat;
                    mtProgress(sub,p,n,count);
                    mvNoteBoard(sub,p,n,count);
                    mtPublishVoice(sub?-1:count);
                }
                else if (v[13]==ENODATA && n==14) {v[39]=v[39]+1;++native_xigua_progress[sub][5];}
                else {
                    mvNoteBoard(sub,nullptr,0,0);
                    mtPublishVoice(sub?-1:0);v[6]=v[6]+1;
                }
                break;
            }
            case MTSms:v[27]=mtField(p,n,0x11);break;
        }
        // A fresh IMS bearer can become usable just after the initial
        // read. Bound the fast phase to six extra read pairs per binding.
        if (i==0 && c.earlyReads<6 && (v[15]!=2 || v[18]!=2)) {
            ++c.earlyReads;c.next=now+2000;
        } else {
            if (i==0) c.earlyReads=6;
            c.next=now+(i==2?5000:15000);
        }
        return true;
    }
    return false;
}
static bool mtReply(const cbq_result &r,uint32_t node,uint32_t port,const uint8_t *p,unsigned n) {
    if (!p || n<7 || r.channel!=CBQ_INTERNAL || r.kind!=CBQ_TO_HOST) return false;
    return mtLineReply(0,r,node,port,p,n) || mtLineReply(1,r,node,port,p,n);
}
}
