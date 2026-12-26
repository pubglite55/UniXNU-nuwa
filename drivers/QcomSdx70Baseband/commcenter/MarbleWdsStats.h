// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../ims/QcomModemWdsSession.h"
// WDS Get Packet Statistics (0x24), per embedded connection. Observation
// failures must never end an otherwise working WDS session.
struct MarbleWdsStats {
    uint32_t fields;
    uint32_t packets[8];
    uint32_t bytes[4];
};
static inline unsigned marbleStatsRequest(uint8_t *p,unsigned cap,uint16_t txn) {
    if (!p || !txn || cap<14) return 0;
    const unsigned n=cbd_tlv_u32(p+7,cap-7,1,0x3ff);
    return n==7?cbd_request(p,txn,0x24,n):0;
}
static inline int marbleStatsDecode(const uint8_t *p,unsigned n,uint16_t txn,MarbleWdsStats &out) {
    if (!txn || !mwds_unique(p,n) || p[0]!=2 || cbd_rd16(p+1)!=txn || cbd_rd16(p+3)!=0x24)
        return EPROTO;
    const auto *res=mwds_field(p,n,2,4);
    if (!res || cbd_rd16(res)>1 || !!cbd_rd16(res)!=!!cbd_rd16(res+2)) return EPROTO;
    if (cbd_rd16(res)) return -int(cbd_rd16(res+2));
    MarbleWdsStats v={};
    for (unsigned i=0;i<10;++i) {
        const unsigned tag=i<6?0x10+i:(i<8?0x1d+i-6:0x19+i-8);
        uint32_t size=0;const auto *val=cbd_find(p,n,tag,&size);
        if (!val) continue;
        if (size!=(i<8?4u:8u)) return EPROTO;
        v.fields|=1u<<i;
        if (i<8) v.packets[i]=cbd_rd32(val);
        else {v.bytes[2*(i-8)]=cbd_rd32(val);v.bytes[2*(i-8)+1]=cbd_rd32(val+4);}
    }
    if (!v.fields) return ENODATA;
    out=v;return 0;
}
