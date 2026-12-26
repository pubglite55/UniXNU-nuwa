// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XiguaNasControlLifetime.h"
#include "XiguaNasPlmnName.h"
#include "MarbleRadioStatus.h"
// From breezeczz/unixnu-xigua cba129f, CommCenterNasState.inc. Use the
// same one-byte, zero-based NAS subscription as CommCenterSignalBinding.
// Bind affects only the dedicated client. It never selects a data SIM.
static inline unsigned marble_nas_bind(unsigned sub,uint16_t txn,uint8_t *p,unsigned room) {
    const uint8_t q[]={0,uint8_t(txn),uint8_t(txn>>8),0x45,0,4,0,1,1,0,uint8_t(sub)};
    if (sub>1 || !txn || !p || room<sizeof q) return 0;
    __builtin_memcpy(p,q,sizeof q);
    return sizeof q;
}
static inline unsigned marble_nas_subscribe(uint16_t txn,bool minimal,uint8_t *p,unsigned room) {
    constexpr unsigned kNasRegisterEvents=3,kNasRegisterSystem=0x18,kNasRegisterSignal=0x19,
        kNasRegisterServing=0x13,kNasRegisterOperatorName=0x1e;
    const uint8_t subscribe_full[] = {0, static_cast<uint8_t>(txn), static_cast<uint8_t>(txn >> 8),
                                      kNasRegisterEvents, 0, 16, 0, kNasRegisterSystem, 1, 0, 1,
                                      kNasRegisterSignal, 1, 0, 1, kNasRegisterServing, 1, 0, 1,
                                      kNasRegisterOperatorName, 1, 0, 1};
    const uint8_t subscribe_min[] = {0, static_cast<uint8_t>(txn), static_cast<uint8_t>(txn >> 8),
                                     kNasRegisterEvents, 0, 12, 0, kNasRegisterSystem, 1, 0, 1,
                                     kNasRegisterSignal, 1, 0, 1, kNasRegisterServing, 1, 0, 1};
    const unsigned bytes=minimal?sizeof subscribe_min:sizeof subscribe_full;
    if (!txn || !p || room<bytes) return 0;
    __builtin_memcpy(p,minimal?subscribe_min:subscribe_full,bytes);
    return bytes;
}
static inline int marble_nas_result(const uint8_t *p,unsigned n,unsigned txn,unsigned msg) {
    if (!p || n<7 || p[0]!=2 || xigua_nas_u16(p+1)!=txn || xigua_nas_u16(p+3)!=msg) return -2;
    if (n>8192 || xigua_nas_u16(p+5)!=n-7) return -1;
    int result=-1; uint8_t seen[32]={};
    for (unsigned at=7;at<n;) {
        if (n-at<3) return -1;
        unsigned t=p[at],z=xigua_nas_u16(p+at+1);at+=3;
        if (z>n-at || (seen[t/8]&(1u<<(t%8)))) return -1;
        seen[t/8]|=(uint8_t)(1u<<(t%8));
        if (t==2) {
            if (z!=4 || xigua_nas_u16(p+at)>1) return -1;
            result=(int)xigua_nas_u16(p+at+2);
            if (!!result!=!!xigua_nas_u16(p+at)) return -1;
        }
        at+=z;
    }
    return result;
}
// Explicit marble-online=1 trial. Require a completed power transition,
// a fresh DMS read, the actual READY USIM and clean RMTFS/QRTR accounting.
static inline bool marble_trial_allowed(const volatile int32_t d[8],const volatile int32_t u[8],
        const volatile int32_t sim[11],const volatile uint32_t ctrl[20],
        const volatile uint32_t fs[10],unsigned registered,bool secondary=false) {
    // Legacy UIM summary fields u[4..7] describe only card 1. For a sole
    // secondary use its verified physical route and decoded USIM state.
    const bool ready=secondary ?
        (sim[4]==1 && sim[8]==1 && sim[9]==2 && sim[10]==7) :
        (u[4]==1 && !u[5] && u[7]>=0 && u[7]<u[6] &&
         sim[3]==1 && sim[6]==2 && sim[7]==7);
    return d[1]>0 && !d[2] && (d[3]==1 || d[3]==3 || d[3]==5) && (d[4]==-1 || d[4]==0) &&
        (d[5]==-1 || d[5]==0) && u[1]>0 && !u[2] && ready &&
        ctrl[1] && (ctrl[2]==3 || (ctrl[2]==0 && d[3]==5)) && ctrl[4] && ctrl[5]==(unsigned)d[3] &&
        (ctrl[7]==0 || ctrl[7]==7) && ctrl[10] && !ctrl[11] && !ctrl[18] &&
        fs[0]==15 && (fs[1]&3)==3 && fs[2] && !fs[6] && !fs[7] && !fs[8] && !fs[9] && registered;
}

// libqmi QmiNasChangeDuration=POWER_CYCLE (0), never PERMANENT.
// Query the current mask and require that LTE was already allowed.
static inline unsigned marble_nas_lte(uint16_t txn,uint16_t current,uint8_t *p,unsigned cap) {
    const uint8_t msg[]={0,(uint8_t)txn,(uint8_t)(txn>>8),0x33,0,9,0,0x11,2,0,0x10,0,0x17,1,0,0};
    if (!txn || !(current&0x10) || !p || cap<sizeof msg) return 0;
    __builtin_memcpy(p,msg,sizeof msg);return sizeof msg;
}
static inline unsigned marble_nas_pref(const uint8_t *p,unsigned n,unsigned txn) {
    if (marble_nas_result(p,n,txn,0x34)) return 0;
    for (unsigned i=7;i<n;i+=3+xigua_nas_u16(p+i+1))
        if (p[i]==0x11 && xigua_nas_u16(p+i+1)==2) return xigua_nas_u16(p+i+3);
    return 0;
}
