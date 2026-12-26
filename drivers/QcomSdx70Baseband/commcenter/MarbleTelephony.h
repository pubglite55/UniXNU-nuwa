// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read-only subset of xigua/CommCenterTelephonyReference.inc for both
// GW subscriptions. A per-client Bind does not select a different DDS.
#pragma once
#include "../ims/QcomModemWdsSession.h"
#include "../ims/XiguaVoiceCallState.h"
enum MarbleTelKind : unsigned { MTAReg, MTAServices, MTSettings, MTCalls, MTSms, MTNotify, MTCount };
struct MarbleTelQuery { uint8_t service,version,bind,tag,width,read; };
constexpr MarbleTelQuery mtQueries[MTCount]={
    {0x21,1,0x33,0x10,4,0x20}, {0x21,1,0x33,0x10,4,0x21},
    {0x12,1,0x98,1,4,0x90}, {9,2,0x44,1,1,0x2f}, {5,1,0x4c,1,1,0x5c},
    {9,2,0x44,1,1,0x03}
};
static inline unsigned mtRequest(unsigned kind,bool bind,uint16_t txn,uint8_t *p,unsigned room,
                                 unsigned sub=0) {
    if (sub>1 || kind>=MTCount || !txn || !p || room<14) return 0;
    const auto &q=mtQueries[kind];
    const uint8_t line[4]={uint8_t(sub)}; // IMSA, IMSS, VOICE and WMS use 0/1.
    // VOICE Indication Register enables call notifications for this bound client only.
    const uint8_t on=1;
    const unsigned len=bind?cbd_tlv(p+7,room-7,q.tag,line,q.width):
        (kind==MTNotify?cbd_tlv(p+7,room-7,0x13,&on,1):0);
    return cbd_request(p,txn,bind?q.bind:q.read,len);
}
static inline int mtField(const uint8_t *sdu,unsigned len,unsigned type,unsigned width=4) {
    const uint8_t *v=mwds_field(sdu,len,type,width);
    if (!v) return -1;
    return width==1?v[0]:(width==2?int(cbd_rd16(v)):static_cast<int>(cbd_rd32(v)));
}
// 0x2f response TLV 0x10, 0x2e indication TLV 1. Ignore entirely the
// optional remote number, display name and URI TLVs.
static inline int mtCalls(const uint8_t *p,unsigned n,XiguaVoiceCallTable &table,
                          int &count,int &state,int &mode,unsigned sub=0) {
    if (sub>1 || !mwds_unique(p,n)) return EPROTO;
    const bool ind=p[0]==4 && cbd_rd16(p+3)==0x2e;
    if (!ind && (p[0]!=2 || cbd_rd16(p+3)!=0x2f)) return EPROTO;
    uint32_t bytes=0;
    const auto *info=cbd_find(p,n,ind?1:0x10,&bytes);
    if (!info) return ind?EPROTO:ENODATA;
    if (!bytes || info[0]>16 || bytes!=1u+7u*info[0]) return EPROTO;
    uint32_t calls[48]={};unsigned ordinary=0;
    int first=0,rat=0;
    for (unsigned i=0;i<info[0];++i) {
        const auto *c=info+1+7*i;
        if (!c[0] || c[1]<1 || c[1]>9 || c[3]<1 || c[3]>2) return EPROTO;
        for (unsigned j=0;j<i;++j) if (info[1+7*j]==c[0]) return EPROTO;
        if (c[2]!=2 || (c[4]!=4 && c[4]!=8)) continue;
        if (!ordinary || c[1]==3) { first=c[1];rat=c[4]; }
        calls[ordinary*3]=c[0]|(sub<<8);calls[ordinary*3+1]=c[1];calls[ordinary*3+2]=c[3];++ordinary;
    }
    if (!xigua_voice_calls_snapshot(table,calls,ordinary)) return EPROTO;
    count=info[0];state=first;mode=rat;return 0;
}
// Preserve transitions shorter than one USB sample. Only the owner of a
// confirmed line binding calls this after validating an All Call Status
// indication. No phone numbers, call IDs, event times or raw TLVs escape.
static inline void mtEvents(volatile uint32_t *stats,const XiguaVoiceCallTable &table,
                            unsigned count,unsigned mode,unsigned sub=0) {
    unsigned ordinary=0,active=0;
    for (const auto &value:table.calls) {
        if (!value) continue;
        const auto call=xigua_voice_unpack(value);
        if (!call.epoch || call.sub!=sub || !call.state || call.state>9 ||
            (call.direction!=1 && call.direction!=2)) continue;
        ++ordinary;
        if (!xigua_voice_terminal(call.state)) ++active;
        const unsigned index=call.direction==1?3:4;
        stats[index]=stats[index]|(1u<<call.state);
    }
    stats[0]=stats[0]+1;
    if (!count) stats[1]=stats[1]+1;
    if (count && ordinary==count && !active) stats[2]=stats[2]+1;
    if (mode==4 || mode==8) stats[5]=stats[5]|(1u<<mode);
    stats[6]=count;
    stats[7]=ordinary;
    stats[8]=active;
    if (count!=ordinary) stats[9]=stats[9]+1;
}
static inline int mtResponse(unsigned kind,bool bind,uint16_t txn,const uint8_t *p,unsigned n) {
    if (kind>=MTCount || !txn || !mwds_unique(p,n) || p[0]!=2 || cbd_rd16(p+1)!=txn ||
        cbd_rd16(p+3)!=(bind?mtQueries[kind].bind:mtQueries[kind].read)) return EPROTO;
    const auto *res=mwds_field(p,n,2,4);
    if (!res || cbd_rd16(res)>1 || !!cbd_rd16(res)!=!!cbd_rd16(res+2)) return EPROTO;
    return -int(cbd_rd16(res+2));
}
