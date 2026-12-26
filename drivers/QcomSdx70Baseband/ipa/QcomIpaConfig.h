/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include "coachz_ipa_qmi.h"
struct MarbleIpaConfig { uint32_t mask, value[15]; };
// CONFIG_REQ v01 carries peripheral parameters, not an install notification.
static inline int marble_ipa_config(const struct ci_msg *msg, struct MarbleIpaConfig *cfg) {
    struct MarbleIpaConfig tmp={0,{0}};
    if (msg->type!=CI_QMI_REQUEST || msg->id!=0x27 || !msg->tlv_len) return -1;
    for (unsigned off=0;off<msg->tlv_len;) {
        if (msg->tlv_len-off<3) return -2;
        const uint8_t *t=msg->tlv+off;
        unsigned k=(unsigned)t[0]-16, n=t[1]+256u*t[2];
        if (k>=15 || n!=(k==1?1u:4u) || n>msg->tlv_len-off-3) return -3;
        if (tmp.mask&(1u<<k)) return -4;
        tmp.mask|=1u<<k;
        tmp.value[k]=k==1?t[3]:ci_le32(t+3);
        off+=3+n;
    }
    *cfg=tmp;
    return 0;
}
