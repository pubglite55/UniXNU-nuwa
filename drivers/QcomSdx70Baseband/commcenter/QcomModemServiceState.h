// SPDX-License-Identifier: BSD-2-Clause-Patent
// ABI used by xigua CommCenterNasState.inc. The device repository does not
// ship this common header. Decode only the fields used by its NAS owners.
#pragma once
#include "MarbleNas.h"
constexpr unsigned kNasService=3,QmNasBind=0x45,QmNasSystemInfo=0x4d;
struct QmNasClient {
    uint32_t local_port,node,port;
    uint64_t epoch;
    unsigned sub;
    uint16_t transaction;
    bool pending,bound;
};
struct QmServiceRatState {
    uint8_t service,true_service,domain;
};
struct QmServiceState {
    QmServiceRatState lte,nr;
    int error;
};
static inline void qm_nas_init(QmNasClient *c,unsigned local,unsigned node,unsigned port,
                               uint64_t epoch,unsigned sub) {
    *c={local,node,port,epoch,sub,0,false,false};
}
static inline unsigned qm_nas_request(QmNasClient *c,unsigned message,uint16_t txn,
                                      uint8_t *out,unsigned room) {
    if (!c || !c->local_port || !c->port || !c->epoch || c->pending || message!=QmNasBind) return 0;
    const auto n=marble_nas_bind(c->sub,txn,out,room);
    if (n) { c->pending=true; c->bound=false; c->transaction=txn; }
    return n;
}
static inline int qm_nas_receive(QmNasClient *c,unsigned local,unsigned node,unsigned port,uint64_t epoch,
                                 const uint8_t *sdu,unsigned bytes) {
    if (!c || !c->pending || local!=c->local_port || node!=c->node ||
        port!=c->port || epoch!=c->epoch) return -2;
    const int rc=marble_nas_result(sdu,bytes,c->transaction,QmNasBind);
    if (rc!=-2) { c->pending=false; c->bound=rc==0; }
    return rc;
}
static inline unsigned qm_service_state_request(unsigned service,unsigned message,uint16_t txn,
                                                uint8_t *out,unsigned room) {
    if (service!=kNasService || message!=QmNasSystemInfo || !txn || !out || room<7) return 0;
    const uint8_t request[]={0,uint8_t(txn),uint8_t(txn>>8),uint8_t(message),0,0,0};
    __builtin_memcpy(out,request,sizeof request);
    return sizeof request;
}
static inline int qm_service_state_response(unsigned service,unsigned message,uint16_t txn,
                                            const uint8_t *p,unsigned n,QmServiceState *out) {
    if (!out || service!=kNasService || message!=QmNasSystemInfo || !txn) return -2;
    const int rc=marble_nas_result(p,n,txn,message);
    if (rc) { out->error=rc; return rc; }
    QmServiceState parsed={{255,255,255},{255,255,255},0};
    for (unsigned at=7;at<n;) {
        const unsigned t=p[at],z=marble_radio_u16(p+at+1);
        at+=3;
        if (t==0x14 || t==0x4a) {
            if (z!=3 || p[at+2]>1) return -1;
            auto &rat=t==0x14?parsed.lte:parsed.nr;
            rat.service=p[at];rat.true_service=p[at+1];
        } else if (t==0x19 || t==0x4b) {
            if (z<2 || p[at]>1) return -1;
            auto &rat=t==0x19?parsed.lte:parsed.nr;
            if (p[at]) rat.domain=p[at+1];
        }
        at+=z;
    }
    *out=parsed;
    return 0;
}
