#pragma once
#include "coachz_ipa_qmi.h"

// IPA v01 0x15 uses fixed arrays even when an equation count is zero.
// Each record contains IP type (4), equations (150), action (4),
// route and mux (5 each), rule ID (4), hashable (1).
enum { MarbleRuleSize=173, MarbleRuleMax=64 };
struct MarbleFilterCache {
    uint8_t rules[MarbleRuleMax][MarbleRuleSize];
    uint8_t xlat[MarbleRuleMax], firewall[MarbleRuleMax];
    unsigned count, generation;
};
static inline int marble_stage_filters(struct MarbleFilterCache *cache,
                                       const struct ci_msg *msg) {
    const uint8_t *lists[3]={0,0,0};
    for (unsigned i=0;i<msg->tlv_len;) {
        if (msg->tlv_len-i<4) return -1;
        const uint8_t *p=msg->tlv+i;
        unsigned n=p[1]+256u*p[2];
        unsigned k=p[0]==0x15?0:p[0]==0x14?1:p[0]==0x17?2:3;
        if (k==3 || lists[k] || n>msg->tlv_len-i-3 || !n ||
            p[3]>MarbleRuleMax || n!=1u+p[3]*(k?4u:MarbleRuleSize)) return -2;
        lists[k]=p+3;
        i+=3+n;
    }
    if (!lists[0]) return -3;
    unsigned count=*lists[0];
    for (unsigned i=0;i<count;i++) {
        const uint8_t *r=lists[0]+1+i*MarbleRuleSize;
        unsigned ip=ci_le32(r);
        // rmnet_ipa copies these fields directly to IPA hardware enums.
        // Marble uses IPA_IP_v4=0 and IPA_IP_v6=1 on the wire.
        if (ip>1 || ci_le32(r+154)>3 || r[158]>1 || r[163]>1 || r[172]>1) return -4;
    }
    for (unsigned k=1;k<=2;k++) if (lists[k])
        for (unsigned i=0;i<*lists[k];i++)
            if (ci_le32(lists[k]+1+4*i)>=count) return -5;
    // QRTR worker is the sole owner. Publish only fully validated requests.
    for (unsigned i=0;i<count;i++) {
        for (unsigned j=0;j<MarbleRuleSize;j++)
            cache->rules[i][j]=lists[0][1+i*MarbleRuleSize+j];
        cache->xlat[i]=cache->firewall[i]=0;
    }
    for (unsigned k=1;k<=2;k++) if (lists[k])
        for (unsigned i=0;i<*lists[k];i++)
            (k==1?cache->xlat:cache->firewall)[ci_le32(lists[k]+1+4*i)]=1;
    cache->count=count;
    cache->generation++;
    return 0;
}
static inline size_t marble_filter_reply(const struct MarbleFilterCache *cache,
                                        uint16_t txn,uint8_t *out,size_t room) {
    struct ci_buf b={out,room,0,0};
    ci_header(&b,CI_QMI_RESPONSE,txn,0x23);
    ci_u8(&b,2); ci_u16(&b,4); ci_u16(&b,0); ci_u16(&b,0);
    ci_u8(&b,0x11); ci_u16(&b,1+4*cache->count); ci_u8(&b,cache->count);
    for (unsigned i=0;i<cache->count;i++) ci_u32(&b,ci_le32(cache->rules[i]+168));
    return ci_finish(&b);
}
