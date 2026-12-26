// SPDX-License-Identifier: BSD-2-Clause-Patent
// UIM 0x47 describes physical sockets, 0x2f describes logical applications.
// Their card-state enums differ. Indices here are 1-based, with 0 = unknown.
#pragma once
#include "QcomModem.h"

struct MarbleSocket {
    uint8_t presence, active, logical;
};
struct MarbleSockets {
    uint8_t count;
    MarbleSocket slot[5];
};
enum MarbleSimState : uint8_t {
    MsUnknown, MsEmpty, MsInactive, MsWaiting, MsPin, MsPuk, MsBlocked, MsError, MsReady
};
struct MarbleSimLine {
    uint8_t logical, subscription, card, error, type, app;
    MarbleSimState state;
};
struct MarbleSimCards {
    uint8_t count, readyMask;
    MarbleSimLine line[5];
};

// As in xigua's UIM decoder, take the exact provisioned application, even
// when it follows a CSIM. A locked, unprovisioned USIM may report a PIN
// requirement but can never be marked ready. Do not retain AIDs.
static inline MarbleSimCards msCards(const QmStatus &u) {
    MarbleSimCards r={};
    if (!u.cards || u.cards>5) return r;
    r.count=uint8_t(u.cards);
    for (unsigned i=0;i<u.cards;++i) {
        auto &line=r.line[i];
        line.logical=uint8_t(i+1);
        line.card=u.card_state[i];
        line.error=u.card_error[i];
        if (!line.card) { line.state=MsEmpty; continue; }
        if (line.card!=1 || u.application_count[i]>8) { line.state=MsError; continue; }
        line.state=MsWaiting;
        unsigned app=8, bindings=0;
        for (unsigned sub=0;sub<2;++sub) {
            const unsigned gw=u.provisioning_index[2*sub];
            if ((gw>>8)!=i) continue;
            ++bindings;
            app=gw&255;
            line.subscription=uint8_t(sub+1);
        }
        if (bindings>1 || (bindings && app>=u.application_count[i])) {
            line.subscription=0;
            line.state=MsError;
            continue;
        }
        if (!bindings) {
            for (unsigned j=0;j<u.application_count[i];++j) {
                if (u.application_type[i][j]!=2) continue;
                if (app!=8) { app=8; break; }
                app=j;
            }
            if (app==8) continue;
        }
        line.type=u.application_type[i][app];
        line.app=u.application_state[i][app];
        if (line.type!=2) continue;
        switch (line.app) {
        case 2: line.state=MsPin; break;
        case 3: line.state=MsPuk; break;
        case 5: line.state=MsBlocked; break;
        case 6: line.state=MsError; break;
        case 7:
            if (bindings) {
                line.state=MsReady;
                r.readyMask|=uint8_t(1u<<(line.subscription-1));
            }
            break;
        default: break;
        }
    }
    return r;
}
static inline MarbleSimLine msSocket(const MarbleSockets &s,const MarbleSimCards &c,unsigned i) {
    MarbleSimLine line={};
    if (i>=s.count || i>=5) return line;
    const auto &p=s.slot[i];
    if (p.active && p.logical && p.logical<=c.count && p.logical<=5)
        line=c.line[p.logical-1];
    // A socket can be active and empty. Error/NO_ATR on its logical
    // card alone does not establish that the physical socket is empty.
    if (p.presence==1) { line={}; line.state=MsEmpty; }
    else if (p.presence!=2) line={};
    else if (!p.active) line.state=MsInactive;
    else if (!line.logical || line.state==MsEmpty) line.state=MsWaiting;
    return line;
}
static inline unsigned msRequest(uint16_t txn,uint8_t *b,unsigned n) {
    if (!txn || !b || n<7) return 0;
    const uint8_t q[]={0,uint8_t(txn),uint8_t(txn>>8),0x47,0,0,0};
    __builtin_memcpy(b,q,sizeof q);
    return sizeof q;
}
static inline uint32_t msLe32(const uint8_t *p) {
    return marble_radio_u16(p) | (uint32_t(marble_radio_u16(p+2))<<16);
}
// Borrow only from a fully checked slot reply. Never keep identifiers in
// the monitor, its diagnostics or an asynchronous mailbox.
struct MarbleSlotView { const uint8_t *ef[2]; };
static inline int msResponse(const uint8_t *p,unsigned n,uint16_t txn,MarbleSockets &out,
                             MarbleSlotView *view=nullptr) {
    MarbleSlotView found={};
    if (view) *view={};
    if (!p || n<7 || !txn || p[0]!=2 || marble_radio_u16(p+1)!=txn ||
        marble_radio_u16(p+3)!=0x47) return -2;
    if (n>8192 || marble_radio_u16(p+5)!=n-7) return -1;
    MarbleSockets s={};
    int result=-1;
    unsigned logicalMask=0;
    uint8_t seen[32]={};
    for (unsigned at=7;at<n;) {
        if (n-at<3) return -1;
        const unsigned t=p[at],z=marble_radio_u16(p+at+1);
        at+=3;
        if (z>n-at || (seen[t/8]&(1u<<(t%8)))) return -1;
        seen[t/8]|=uint8_t(1u<<(t%8));
        const auto *v=p+at;
        at+=z;
        if (t==2) {
            if (z!=4 || marble_radio_u16(v)>1) return -1;
            result=int(marble_radio_u16(v+2));
            if (!!result!=!!marble_radio_u16(v)) return -1;
        } else if (t==0x10) {
            if (!z || !v[0] || v[0]>5) return -1;
            s.count=v[0];
            unsigned off=1;
            for (unsigned i=0;i<s.count;++i) {
                if (z-off<10 || z-off-10<v[off+9]) return -1;
                const auto presence=msLe32(v+off),active=msLe32(v+off+4);
                const unsigned logical=active?v[off+8]:0;
                if (presence>2 || active>1 || (active && (!logical || logical>5 ||
                    (logicalMask&(1u<<logical))))) return -1;
                if (logical) logicalMask|=1u<<logical;
                s.slot[i]={uint8_t(presence),uint8_t(active),uint8_t(logical)};
                if (view && i<2 && presence==2 && active && v[off+9]==10)
                    found.ef[i]=v+off+10;
                off+=10u+v[off+9];
            }
            if (off!=z) return -1;
        } else if (t==0x11 || t==0x12) {
            if (!z || v[0]>5) return -1;
            const unsigned fixed=t==0x11?7:1;
            unsigned off=1;
            for (unsigned i=0;i<v[0];++i) {
                if (z-off<fixed) return -1;
                const unsigned bytes=v[off+(t==0x11?5:0)];
                if (z-off-fixed<bytes) return -1;
                off+=fixed+bytes;
            }
            if (off!=z) return -1;
        }
    }
    if (result) return result;
    if (!s.count) return -1;
    out=s;
    if (view) *view=found;
    return 0;
}

// A nonzero route is a verified physical/logical pair for a GW subscription.
// It changes on remapping even if the logical UIM state remains READY.
static inline uint16_t msRoute(const MarbleSockets &s,const MarbleSimCards &c,unsigned sub) {
    if (sub>1 || !(c.readyMask&(1u<<sub))) return 0;
    uint16_t route=0;
    for (unsigned i=0;i<2;++i) {
        const auto line=msSocket(s,c,i);
        if (line.state!=MsReady || line.subscription!=sub+1) continue;
        if (route) return 0;
        route=uint16_t(((i+1)<<8)|line.logical);
    }
    return route;
}

// The IPA WAN rings are shared. A ready slot 2 can bring them up even
// before slot 1 has ever had a SIM. This does not choose the data SIM.
static inline bool msSecondaryOnly(const MarbleSockets &s,const MarbleSimCards &cards,
                                   const volatile int32_t uim[11],bool enabled) {
    return enabled && !uim[3] && uim[4]==1 && uim[8]==1 && uim[9]==2 && uim[10]==7 &&
        s.count==2 && s.slot[0].presence==1 && !cards.line[1].error &&
        msRoute(s,cards,1)==0x202;
}
