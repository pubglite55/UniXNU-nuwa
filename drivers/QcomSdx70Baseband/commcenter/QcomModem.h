// SPDX-License-Identifier: BSD-2-Clause-Patent
// Marble adapter for the public xigua owner and CommCenter policy headers.
// Only DMS operating mode and UIM application state are decoded here.
#pragma once
#include <stddef.h>
#include "MarbleRadioStatus.h"
enum { QmDmsMode=0x2d, QmOk=0, QmUnrelated=-2, QmMalformed=-1, QmRemoteError=1 };
typedef struct {
    unsigned cards;
    uint16_t provisioning_index[4];
    uint8_t card_state[5], card_error[5], application_count[5], application_type[5][8], application_state[5][8];
    uint8_t operating_mode, hardware_restricted_present, hardware_restricted;
    uint16_t offline_reason;
} QmStatus;
static inline size_t qm_request(unsigned op, uint16_t txn, uint8_t *b, size_t n) {
    if (op!=QmDmsMode || !b || n<7 || !txn) return 0;
    b[0]=0; b[1]=(uint8_t)txn; b[2]=(uint8_t)(txn>>8); b[3]=0x2d; b[4]=b[5]=b[6]=0;
    return 7;
}
static inline int qm_response(unsigned op, uint16_t txn, const uint8_t *p, unsigned n, QmStatus *u) {
    if (!p || !u || op!=QmDmsMode) return QmMalformed;
    uint32_t v[5];
    int rc=marble_radio_decode(0,txn,p,n,v);
    if (rc) return rc>0 ? QmRemoteError : rc;
    u->operating_mode=(uint8_t)v[0];
    u->offline_reason=v[1]==UINT32_MAX ? 0 : (uint16_t)v[1];
    u->hardware_restricted_present=v[2]!=UINT32_MAX;
    u->hardware_restricted=u->hardware_restricted_present ? (uint8_t)v[2] : 0;
    return QmOk;
}
// Call only after marble_radio_decode validated this transaction and its TLVs.
// Walk the logical cards, skipping variable-length AIDs without retaining them.
// The optional view borrows bytes only until the current receive callback returns.
typedef struct { const uint8_t *aid[2]; uint8_t len[2],count[2],pin[2],upin[2]; } MarbleUsimView;
static inline int marble_uim_view(const uint8_t *b, unsigned n, QmStatus *u, MarbleUsimView *view) {
    MarbleUsimView temp={}; int found=0;
    if (!b || !u || n<7 || marble_radio_u16(b+5)!=n-7) return 0;
    for (unsigned i=7;i<n;) {
        if (n-i<3) return 0;
        unsigned t=b[i], z=marble_radio_u16(b+i+1); i+=3;
        if (n-i<z) return 0;
        const uint8_t *p=b+i; i+=z;
        if (t!=0x10) continue;
        if (found++ || z<9 || !p[8] || p[8]>5) return 0;
        for (unsigned k=0;k<4;k++) u->provisioning_index[k]=(uint16_t)marble_radio_u16(p+2*k);
        u->cards=p[8];
        unsigned off=9;
        for (unsigned s=0;s<u->cards;s++) {
            if (z-off<6 || p[off+5]>8) return 0;
            if (s<2) temp.upin[s]=p[off+1];
            u->card_state[s]=p[off]; u->card_error[s]=p[off+4];
            u->application_count[s]=p[off+5]; off+=6;
            for (unsigned a=0;a<u->application_count[s];a++) {
                if (z-off<14 || p[off+6]>32 || z-off<14u+p[off+6]) return 0;
                u->application_type[s][a]=p[off]; u->application_state[s][a]=p[off+1];
                if (s<2 && p[off]==2) {
                    ++temp.count[s]; temp.len[s]=p[off+6]; temp.aid[s]=p+off+7;
                    temp.pin[s]=p[off+8+temp.len[s]];
                }
                off+=14u+p[off+6];
            }
        }
        if (off!=z) return 0;
    }
    if (found && view) *view=temp;
    return found;
}
static inline int marble_uim_apps(const uint8_t *b,unsigned n,QmStatus *u) {
    return marble_uim_view(b,n,u,NULL);
}
