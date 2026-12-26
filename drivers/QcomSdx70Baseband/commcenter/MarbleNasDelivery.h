// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "XiguaNasControlLifetime.h"
// Count only validated NAS frames accepted by the host queue. No payloads,
// subscriber identifiers, client IDs or call details leave the bridge.
static inline void marbleNasDelivery(const uint8_t *frame,unsigned n,volatile uint32_t *d) {
    if (!marbleHostFrame(frame,n) || frame[4]!=3) return;
    const uint8_t *s=frame+CBQ_HDR;
    const unsigned bytes=n-CBQ_HDR, msg=cbq_rd16(s+3);
    const bool response=s[0]==2;
    const bool signal=response?msg==0x4f:s[0]==4 && msg==0x51;
    if (!signal && !(response && (msg==0x20 || msg==0x50 || msg==0x6c || msg==3))) return;
    unsigned mask=0,error=0;bool result=false;
    const uint8_t *nr=nullptr,*q=nullptr;
    for (unsigned i=7;i<bytes;) {
        if (bytes-i<3) {++d[11];return;}
        const auto t=s[i];const unsigned len=cbq_rd16(s+i+1);i+=3;
        if (len>bytes-i) {++d[11];return;}
        if (t==2 && len==4) {result=true;error=cbq_rd16(s+i)?cbq_rd16(s+i+2)+1u:0u;}
        if (signal && xigua_nas_signal_field_valid(t,s+i,len)) {
            if (t==0x14) mask|=1;
            if (t==0x17) {mask|=2;nr=s+i;}
        }
        if (t==0x18 && len==2) q=s+i;
        i+=len;
    }
    if (response && !result) {++d[11];return;}
    if (!signal) {
        const unsigned index=msg==0x20?12:msg==0x50?13:msg==0x6c?14:15;
        ++d[index];if (error) ++d[index+4];
        return;
    }
    ++d[response?0:1];
    if (error) {++d[2];d[3]=error-1;return;}
    if (!mask) {++d[4];return;}
    if (mask&1) ++d[5];
    if (nr) {
        ++d[6];d[7]=uint32_t(int16_t(cbq_rd16(nr)));d[8]=uint32_t(int16_t(cbq_rd16(nr+2)));
        if (q) {++d[9];d[10]=uint32_t(int16_t(cbq_rd16(q)));}
    }
}
