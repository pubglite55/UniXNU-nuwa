// SPDX-License-Identifier: BSD-2-Clause-Patent
// Bounded QMI view for the xigua IMS DCM parser. The borrowed buffer is
// valid only during dispatch of this QRTR datagram on the MPSS worker.
#pragma once
#include <stdint.h>
enum : uint8_t { QM_ROUTER_QMI_REQUEST=0,QM_ROUTER_QMI_RESPONSE=2,QM_ROUTER_QMI_INDICATION=4,
                 QM_ROUTER_QMI_HEADER=7 };
struct QmQrtrQmiMessage {
    uint8_t type;
    uint16_t transaction,message,length;
    const uint8_t *tlvs;
};
static inline bool marbleQmiView(const uint8_t *p,unsigned n,QmQrtrQmiMessage &out) {
    if (!p || n<7 || n>8192 || (p[0]!=0 && p[0]!=2 && p[0]!=4) ||
        unsigned(p[5]+256*p[6])!=n-7) return false;
    uint8_t seen[32]={};
    for (unsigned i=7;i<n;) {
        if (n-i<3) return false;
        const unsigned t=p[i],z=p[i+1]+256u*p[i+2];i+=3;
        if (z>n-i || (seen[t/8]&(1u<<(t%8)))) return false;
        seen[t/8]|=uint8_t(1u<<(t%8));i+=z;
    }
    out={p[0],uint16_t(p[1]+256*p[2]),uint16_t(p[3]+256*p[4]),uint16_t(n-7),p+7};
    return true;
}
