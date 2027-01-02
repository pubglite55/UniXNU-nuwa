// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "QcomIpaFilter.h"

// IPA v01 FILTER_INSTALLED_NOTIF_REQ. Only the WAN producer's committed
// generation may be announced. The modem owns the rule identifiers.
// Per Qualcomm SM8550 dataipa ipa_qmi_service.c:1522, rule_id_len == 0 is valid (clear rules).
static inline size_t marble_ipa_notify_txn(const struct MarbleFilterCache *cache,
                                           const volatile int32_t pub[12],
                                           uint16_t txn,
                                           uint8_t *out, size_t room) {
    if (!cache || !pub || !out || !txn || !cache->generation ||
        cache->count > MarbleRuleMax || !pub[0] || !pub[1] || pub[2] ||
        pub[8]<5 || pub[9]!=4 || (unsigned)pub[10]!=cache->generation || pub[11]) return 0;
    struct ci_buf b={out,room,0,0};
    ci_header(&b,CI_QMI_REQUEST,txn,0x24);
    ci_tlv_u32(&b,1,2);
    ci_u8(&b,2); ci_u16(&b,2); ci_u16(&b,0);
    ci_u8(&b,3); ci_u16(&b,1); ci_u8(&b,0);
    ci_u8(&b,0x17); ci_u16(&b,1+4*cache->count); ci_u8(&b,cache->count);
    for (unsigned i=0;i<cache->count;++i) ci_u32(&b,ci_le32(cache->rules[i]+168));
    return ci_finish(&b);
}
static inline size_t marble_ipa_notify(const struct MarbleFilterCache *cache,
                                      const volatile int32_t pub[12],
                                      uint8_t *out, size_t room) {
    return marble_ipa_notify_txn(cache, pub, 2u, out, room);
}
// 0 accepted, positive QMI error, -1 malformed, -2 unrelated.
static inline int marble_ipa_notify_reply_txn(const uint8_t *p, size_t n, uint16_t txn) {
    struct ci_msg m;
    if (!p || !txn || !ci_parse(p,n,&m) || m.type!=CI_QMI_RESPONSE || m.txn!=txn || m.id!=0x24) return -2;
    if (n!=CI_QMI_HDR+m.tlv_len || m.tlv_len!=7 || m.tlv[0]!=2 ||
        m.tlv[1]!=4 || m.tlv[2]) return -1;
    unsigned result=m.tlv[3]+256u*m.tlv[4], error=m.tlv[5]+256u*m.tlv[6];
    return result>1 || !!result!=!!error ? -1 : (int)error;
}
static inline int marble_ipa_notify_reply(const uint8_t *p, size_t n) {
    return marble_ipa_notify_reply_txn(p, n, 2u);
}
