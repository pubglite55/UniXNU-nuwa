/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "QcomIpaFilter.h"

// Convert one v01 filter_spec_ex/ex2 to an IPA v5.1/v5.5 rule. Caller supplies
// priority in the original per-family order, before hash table splitting.
// Only emit the equation types verified on marble/SM8550. Never drop an equation.
// Per SM8550 dataipa (rmnet_ipa.c:748-750, 1012-1043; ipahal_fltrt.c:826-942;
// ipahal_fltrt_i.h:423-441), struct ipa5_5_flt_rule_hw_hdr has no mux_id field:
// Q6 UL rules carry any QMAP mux matching inside eq_attrib.metadata_meq32 (r[143]),
// while is_mux_id_valid (r[163]) / mux_id (r[164..167], <=255 per ipa_qmi_service_v01.h)
// is informational metadata that rmnet_ipa does not pass to ipa3_add_flt_rule().
static inline size_t marble_ipa_rule(const uint8_t r[MarbleRuleSize],
                                     unsigned priority, uint8_t *out, size_t room)
{
    const unsigned bitmap=r[4]|(r[5]<<8);
    const unsigned action=ci_le32(r+154), route=ci_le32(r+159), id=ci_le32(r+168);
    if (ci_le32(r)>1 || !bitmap || priority>255 || id>=1023 || action>3 ||
        r[158]!=1 || route>=19 || r[163]>1 || (r[163] && ci_le32(r+164)>255u) ||
        r[172]>1) return 0;
    // Pure ACK, protocol, offset MEQ32, IHL MEQ32, metadata, IHL EQ16.
    if (r[6]>1 || r[8]>1 || r[21]>1 || r[57]>1 || r[143]>1 || r[47]>1 ||
        r[10] || r[40] || r[42] || r[51] || r[76] || r[153]) return 0;
    const unsigned enabled=r[6]|(r[8]<<1)|(r[21]<<5)|(r[57]<<7)|
                           (r[143]<<9)|(r[47]<<13);
    if (bitmap!=enabled) return 0;
    const unsigned extra=r[6]+r[8]+r[21]+r[57]+r[47];
    const unsigned size=8+(extra?8:0)+8*(r[21]+r[57]+r[143]+r[47]);
    if (room<size) return 0;
    const uint64_t header=bitmap|((uint64_t)route<<16)|((uint64_t)priority<<32)|
        ((uint64_t)id<<42)|((uint64_t)action<<52)|(UINT64_C(1)<<62);
    for (unsigned i=0;i<8;i++) out[i]=(uint8_t)(header>>(8*i));
    for (unsigned i=8;i<size;i++) out[i]=0;
    unsigned x=8, data=extra?16:8;
    if (r[6]) out[x++]=0;
    if (r[8]) out[x++]=r[9];
    if (r[21]) out[x++]=r[22];
    if (r[57]) out[x++]=r[58];
    if (r[47]) out[x++]=r[48];
    const unsigned offsets[]={21,57,143};
    for (unsigned i=0;i<3;i++) {
        const unsigned at=offsets[i];
        if (r[at]) for (unsigned j=0;j<8;j++) out[data++]=r[at+2+j];
    }
    if (r[47]) { out[data]=r[49]; out[data+1]=r[50]; }
    return size;
}

// Four independent 4 KiB system tables in an unpublished part of the AP
// DMA arena. Order is v4 linear/hash, then v6 linear/hash. Keep a zero
// terminator on each list. No hardware pointer is changed by this helper.
static inline int marble_ipa_rule_tables(const struct MarbleFilterCache *cache,
                                         uint8_t *tables, size_t room, unsigned used[4])
{
    if (!cache || !tables || !used || room<0x4000 || cache->count>MarbleRuleMax) return -1;
    unsigned priorities[2]={0,0}, sizes[4]={0,0,0,0};
    for (unsigned j=0;j<4;j++) used[j]=0;
    for (unsigned i=0;i<0x4000;i++) tables[i]=0;
    for (unsigned i=0;i<cache->count;i++) {
        const uint8_t *r=cache->rules[i];
        unsigned ip=ci_le32(r);
        if (ip>1 || r[172]>1) return -2;
        unsigned index=2*ip+r[172];
        size_t n=marble_ipa_rule(r,++priorities[ip],tables+4096*index+sizes[index],
                                 4096-8-sizes[index]);
        if (!n) return -3;
        sizes[index]+=(unsigned)n;
    }
    for (unsigned j=0;j<4;j++) used[j]=sizes[j];
    return 0;
}
