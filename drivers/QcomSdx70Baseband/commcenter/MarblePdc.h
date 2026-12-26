// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "coachz_bb_qmux.h"
#include "../ims/QcomModemWdsSession.h"
// xigua cba129f routes PDC through bb_carrier_refresh before QRTR. Its
// implementation is absent. Follow CommCenterAttachProfile's confirmed-reply
// rule, with an extra check for PDC's asynchronous completion. No configuration
// image, subscriber data or persistent changes are introduced by this owner.
static inline bool marblePdcActivate(const cbq_result &r,const uint8_t *sdu) {
    return r.kind==CBQ_TO_MODEM && r.channel<CBQ_CHANNELS && r.cid &&
           r.service==0x24u && sdu && r.len>=CBQ_SDU_HDR &&
           sdu[0]==CBQ_QMI_REQUEST && cbd_rd16(sdu+3)==0x27u;
}

namespace marble_pdc {
constexpr uint32_t kPendingMs=5000,kRepeatMs=15000;
struct Message {
    uint8_t fields[64],length,tokenOffset;
    bool decode(const uint8_t *p,unsigned n) {
        if (n<7 || n-7>sizeof fields || !mwds_unique(p,n) || cbd_rd16(p+3)!=0x27) return false;
        length=uint8_t(n-7);
        tokenOffset=0;
        memcpy(fields,p+7,length);
        for (unsigned i=0;i<length;i+=3+cbd_rd16(fields+i+1)) {
            const unsigned size=cbd_rd16(fields+i+1);
            if (fields[i]==0x10) {
                if (size!=4) return false;
                tokenOffset=uint8_t(i+3);
            }
        }
        return true;
    }
    bool same(const Message &b) const {
        if (b.length!=length || b.tokenOffset!=tokenOffset) return false;
        for (unsigned i=0;i<length;++i) {
            if (tokenOffset && i>=tokenOffset && i<unsigned(tokenOffset)+4) continue;
            if (fields[i]!=b.fields[i]) return false;
        }
        return true;
    }
    bool tokenMatches(const Message &req) const {
        return tokenOffset && req.tokenOffset &&
            cbd_rd32(fields+tokenOffset)==cbd_rd32(req.fields+req.tokenOffset);
    }
    unsigned frame(const cbq_result &r,const Message &req,uint8_t type,unsigned txn,
                   uint8_t *out,unsigned room) const {
        const unsigned n=CBQ_SDU_HDR+length;
        if (room<CBQ_HDR+n || (tokenOffset && !req.tokenOffset)) return 0;
        const unsigned h=cbq_frame_header(out,n,r.service,r.cid);
        auto *s=out+h;
        s[0]=type;cbq_wr16(s+1,txn);cbq_wr16(s+3,0x27);cbq_wr16(s+5,length);
        memcpy(s+7,fields,length);
        if (tokenOffset) memcpy(s+7+tokenOffset,req.fields+req.tokenOffset,4);
        return h+n;
    }
};
struct Client {
    uint64_t epoch;
    uint32_t node,peer,local,generation;
    uint8_t channel,cid;
    bool samePeer(const Client &b) const {
        return epoch && epoch==b.epoch && node==b.node && peer==b.peer;
    }
    bool sameClient(const Client &b) const {
        return samePeer(b) && local==b.local && generation==b.generation &&
            channel==b.channel && cid==b.cid;
    }
};
struct Entry {
    Client source;
    Message req,ack,done;
    uint32_t at;
    uint16_t txn;
    bool complete() const { return ack.length && done.length; }
};
struct Cache {
    Entry entries[6];
    void clear() { for (auto &e:entries) e={}; }
    void expire(const Client &c,uint32_t now) {
        for (auto &e:entries) if (e.source.epoch && (!e.source.samePeer(c) ||
            now-e.at>=(e.complete()?kRepeatMs:kPendingMs))) e={};
    }
    Entry *match(const Client &c,const Message &m,uint32_t now) {
        expire(c,now);
        for (auto &e:entries) if (e.complete() && e.source.samePeer(c) && e.req.same(m)) return &e;
        return nullptr;
    }
    bool record(const Client &c,const Message &m,uint16_t txn,uint32_t now) {
        expire(c,now);
        Entry *empty=nullptr;
        for (auto &e:entries) {
            if (!e.source.epoch) {if (!empty) empty=&e;continue;}
            if (e.complete() || !e.source.sameClient(c)) continue;
            // An untagged completion can only be used with one candidate.
            if (txn==e.txn || m.tokenMatches(e.req) || (!m.tokenOffset && !e.req.tokenOffset)) {
                e={};return false;
            }
        }
        if (!empty || !c.epoch) return false;
        *empty={c,m,{},{},now,txn};
        return true;
    }
    enum Result {Ignored,Invalid,Accepted,Confirmed};
    Result observe(const Client &c,const uint8_t *p,unsigned n,uint32_t now) {
        if (!p || n<7 || (p[0]!=CBQ_QMI_RESPONSE && p[0]!=CBQ_QMI_INDICATION) ||
            cbd_rd16(p+3)!=0x27) return Ignored;
        expire(c,now);
        const bool ack=p[0]==CBQ_QMI_RESPONSE;
        Message m={};
        if (!m.decode(p,n)) {clear();return Invalid;}
        Entry *match=nullptr;
        for (auto &e:entries) {
            if (e.complete() || !e.source.sameClient(c)) continue;
            if (ack && cbd_rd16(p+1)!=e.txn) continue;
            if (m.tokenOffset && !m.tokenMatches(e.req)) continue;
            if (!ack && !m.tokenOffset && e.req.tokenOffset) continue;
            if (match) {clear();return Invalid;}
            match=&e;
        }
        if (!match) return Ignored;
        const auto *result=mwds_field(p,n,ack?2:1,ack?4:2);
        if (!result || (ack?cbd_rd32(result):cbd_rd16(result))) {
            *match={};return Invalid;
        }
        if (ack) match->ack=m; else match->done=m;
        if (!match->complete()) return Accepted;
        match->at=now;
        return Confirmed;
    }
};
}
