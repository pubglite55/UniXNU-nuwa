#pragma once
#include "coachz_ipa_qmi.h"

// IPA v01 0x15 (filter_spec_ex_list) and 0x16 (filter_spec_ex2_list) share the
// identical 173-byte wire layout (SM8550 dataipa ipa_qmi_service_v01.c:676-764,
// 1565-1886, 2011-2071; rmnet_ipa.c:861-903) and use fixed arrays even when an
// equation count is zero. Each record contains IP type (4), equations (150),
// action (4), route and mux (5 each), rule ID (4), hashable (1).
enum {
    MarbleRuleSize           = 173,
    MarbleRuleMax            = 64,
    /* Standard QMI v01 result/error codes (ipa_qmi_service_v01.h:70-86). */
    MarbleQmiResultFailure   = 1u,      /* IPA_QMI_RESULT_FAILURE_V01 */
    MarbleQmiErrMalformed    = 0x0001u, /* IPA_QMI_ERR_MALFORMED_MSG_V01 */
    MarbleQmiErrInternal     = 0x0003u, /* IPA_QMI_ERR_INTERNAL_V01 */
    MarbleQmiErrNotSupported = 0x005eu  /* IPA_QMI_ERR_NOT_SUPPORTED_V01 */
};
struct MarbleFilterCache {
    uint8_t rules[MarbleRuleMax][MarbleRuleSize];
    uint8_t xlat[MarbleRuleMax], firewall[MarbleRuleMax];
    unsigned count, generation;
};
static inline int marble_stage_filters(struct MarbleFilterCache *cache,
                                       const struct ci_msg *msg) {
    const uint8_t *lists[3]={0,0,0};
    unsigned scalar_seen=0, num_ipv4=0, num_ipv6=0;
    for (unsigned i=0;i<msg->tlv_len;) {
        if (msg->tlv_len-i<4) return -1;
        const uint8_t *p=msg->tlv+i;
        unsigned n=p[1]+256u*p[2];
        if (n>msg->tlv_len-i-3) return -2;
        // Optional QMI v01 scalar TLVs per ipa3_install_fltr_rule_req_msg_data_v01_ei:
        // 0x11 source_pipe_index, 0x12 num_ipv4_filters, 0x13 num_ipv6_filters (all u32).
        if (p[0]>=0x11 && p[0]<=0x13) {
            unsigned bit=1u<<(p[0]-0x11u);
            if ((scalar_seen&bit) || n!=4u) return -2;
            scalar_seen|=bit;
            if (p[0]==0x12u) num_ipv4=ci_le32(p+3);
            else if (p[0]==0x13u) num_ipv6=ci_le32(p+3);
            i+=3+n;
            continue;
        }
        // TLV 0x15 (filter_spec_ex_list) and 0x16 (filter_spec_ex2_list) are mutually
        // exclusive per SM8550 dataipa rmnet_ipa.c:861-883.
        unsigned k=(p[0]==0x15 || p[0]==0x16)?0:p[0]==0x14?1:p[0]==0x17?2:3;
        if (k==3 || lists[k] || !n ||
            p[3]>MarbleRuleMax || n!=1u+p[3]*(k?4u:MarbleRuleSize)) return -2;
        lists[k]=p+3;
        i+=3+n;
    }
    if (!lists[0]) {
        // Valid 0-rule clear when MPSS omits optional TLV 0x15/0x16 and explicitly
        // sends 0x12/0x13 with num_ipv4 == 0 && num_ipv6 == 0 (ipa_qmi_service.c:1522).
        if (!(scalar_seen & 6u) || num_ipv4!=0u || num_ipv6!=0u) return -3;
    }
    unsigned count=lists[0]?(unsigned)*lists[0]:0u;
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
// QMI_IPA_INSTALL_FILTER_RULE_RESP_V01 (0x23) error reply: mandatory TLV 0x02
// with result=FAILURE(1) and QMI error code, omitting optional TLV 0x11 rule_id
// (SM8550 dataipa ipa_qmi_service_v01.c:2109-2189).
static inline size_t marble_filter_error_reply(uint16_t txn, uint16_t qmi_error,
                                               uint8_t *out, size_t room) {
    struct ci_buf b={out,room,0,0};
    ci_header(&b,CI_QMI_RESPONSE,txn,0x23);
    ci_u8(&b,2); ci_u16(&b,4);
    ci_u16(&b,MarbleQmiResultFailure);
    ci_u16(&b,qmi_error?qmi_error:MarbleQmiErrInternal);
    return ci_finish(&b);
}
