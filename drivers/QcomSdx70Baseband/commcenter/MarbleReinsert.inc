// SPDX-License-Identifier: BSD-2-Clause-Patent
// MPSS worker only. A previously healthy or verified empty socket arms
// one transient GW activation. Never retain the previous or new USIM AID.
constexpr uint32_t kReinsertPort=kRadioPort+6;
static bool mrPeer() {
    const auto &p=radioPeers[1];
    return native_xigua_sim_slots[0] && native_xigua_nas2[0] && ms.port &&
        ms.node==gRemoteNode && p.node==ms.node && p.port==ms.port && ms.epoch==xiguaEpoch;
}
static void mrScan(uint32_t now) {
    auto &r=ms.recovery;
    r.next=now; r.fastUntil=now+20000;
    if (!ms.waiting) ms.next=now;
}
static void mrRemove(unsigned i,uint32_t now) {
    auto &r=ms.recovery;
    auto &s=r.slot[i];
    if (!s.healthy && !s.removed) return;
    if (!s.removed || s.until || s.since || s.attempted) {
        auto *v=native_xigua_reinsert;
        v[i]=v[i]+1;
        if (r.inflight==i+1) r.inflight=0;
        s={false,true,false,0,0};
        mrScan(now);
    }
}
static void mrPhysical() {
    auto *v=native_xigua_reinsert;
    if (!mrPeer()) return;
    const auto now=mft_ms();
    for (unsigned i=0;i<2 && i<ms.sockets.count;++i) {
        auto &s=ms.recovery.slot[i];
        const auto &slot=ms.sockets.slot[i];
        if (slot.presence==1) {
            ms.recovery.vacantMask|=uint8_t(1u<<i);
            mrRemove(i,now);
            // A physical removal invalidates the last logical answer, too.
            if (ms.recovery.slot[i].removed && ms.cards.line[i].card==1) {
                ms.cards.line[i]={}; ms.cards.readyMask&=uint8_t(~(1u<<i));
                radioPeers[1].waiting=false;
                native_xigua_uim[3+i]=0;
                msPublish();
            }
            continue;
        }
        if (slot.presence!=2) continue;
        if (!slot.active || slot.logical!=i+1) {
            if (slot.active && slot.logical!=i+1) {
                s={}; ms.recovery.vacantMask&=uint8_t(~(1u<<i));
            }
            continue;
        }
        if (ms.recovery.vacantMask&(1u<<i)) {
            ms.recovery.vacantMask&=uint8_t(~(1u<<i));
            if (!s.healthy && !s.removed) s.removed=true;
            mrScan(now);
        }
        if (msRoute(ms.sockets,ms.cards,i)==0x101u*(i+1)) {
            if (s.removed) v[10+i]=v[10+i]+1;
            s={true,false,false,0,0};
        } else if (s.removed && !s.until) {
            s.until=now+30000; mrScan(now);
        }
    }
}
// Only a validated absence may withdraw a route here. Indications never
// publish a new route. Discard pre-event transactions before the next poll.
extern "C" void marble_uim_changed(const uint8_t *p,unsigned n) {
    if (!mrPeer() || !p || n<7 || p[0]!=4 || marble_radio_u16(p+3)!=0x32) return;
    QmStatus u={};
    auto *v=native_xigua_reinsert;
    v[12]=v[12]+1;
    const auto now=mft_ms();
    if (marble_uim_apps(p,n,&u)) {
        const auto fresh=msCards(u);
        if (!__builtin_memcmp(&fresh,&ms.cards,sizeof fresh)) return;
        auto held=ms.cards;
        for (unsigned i=0;i<2 && i<fresh.count;++i) {
            if (!fresh.line[i].card) mrRemove(i,now);
            auto &line=held.line[i];
            if (line.card!=1 || fresh.line[i].card==1) continue;
            if (line.subscription) {
                held.readyMask&=uint8_t(~(1u<<(line.subscription-1)));
                native_xigua_uim[2+line.subscription]=0;
            }
            line=fresh.line[i];
        }
        msObserve(held);
    }
    // Coalesce repeated notifications from different CommCenter clients.
    // Genuine removals have already been withdrawn above.
    if (ms.recovery.fastUntil && int32_t(ms.recovery.next-now)>0 &&
        int32_t(ms.recovery.next-now)<=950 && !ms.cards.readyMask) return;
    radioPeers[1].waiting=false; ms.waiting=false;
    mrScan(now);
}
static bool mrPinSafe(unsigned pin) {return pin==0 || pin==2 || pin==3;}
static void mrSample(const QmStatus &u,const MarbleUsimView &view) {
    if (!mrPeer()) return;
    auto *v=native_xigua_reinsert;
    auto &r=ms.recovery;
    const uint32_t now=mft_ms();
    for (unsigned i=0;i<2 && i<u.cards;++i) {
        auto &s=r.slot[i];
        if (!s.removed || s.attempted) continue;
        const auto &slot=ms.sockets.slot[i];
        const auto &line=ms.cards.line[i];
        if (!s.until || int32_t(now-s.until)>=0 || i>=ms.sockets.count ||
            slot.presence!=2 || !slot.active || slot.logical!=i+1 ||
            line.card!=1 || line.error || line.subscription || line.type!=2 ||
            line.app!=1 || line.state!=MsWaiting || u.provisioning_index[2*i]!=0xffff ||
            view.count[i]!=1 || !view.aid[i] || view.len[i]<5 || view.len[i]>32 ||
            !mrPinSafe(view.pin[i]) || !mrPinSafe(view.upin[i])) {
            s.since=0; continue;
        }
        v[2+i]=v[2+i]+1;
        if (!s.since) {s.since=now; continue;}
        const auto *dms=native_radio_status[0];
        v[14]=dms[3]; v[15]=view.pin[i];
        if (now-s.since<2500 || r.inflight || gTxCount || dms[1]<=0 || dms[2] ||
            dms[3]!=0 || dms[5]>0 || radioPeers[0].waiting) continue;
        if (!++r.txn) ++r.txn;
        const uint8_t len=view.len[i];
        uint8_t req[49]={0,uint8_t(r.txn),uint8_t(r.txn>>8),0x38,0,uint8_t(10+len),0,
            1,2,0,uint8_t(2*i),1,0x10,uint8_t(2+len),0,uint8_t(i+1),len};
        __builtin_memcpy(req+17,view.aid[i],len);
        s.attempted=true; v[4+i]=v[4+i]+1;
        const int rc=qrtrEmit(QCOM_QRTR_DATA,kReinsertPort,ms.node,ms.port,req,17+len);
        v[6+i]=rc ? -EIO : -EINPROGRESS;
        if (!rc) {r.inflight=uint8_t(i+1);r.deadline=now+4000;}
    }
}
static void mrReply(uint32_t node,uint32_t port,const uint8_t *p,unsigned n) {
    auto &r=ms.recovery;
    auto *v=native_xigua_reinsert;
    const auto now=mft_ms();
    if (!mrPeer() || !r.inflight || node!=ms.node || port!=ms.port ||
        int32_t(now-r.deadline)>=0 || n<7 || p[0]!=2 || marble_radio_u16(p+1)!=r.txn ||
        marble_radio_u16(p+3)!=0x38) {v[13]=v[13]+1;return;}
    int rc=-1;
    if (marble_radio_u16(p+5)==n-7) {
        for (unsigned at=7;at<n;) {
            if (n-at<3) {rc=-1;break;}
            const unsigned tag=p[at],len=marble_radio_u16(p+at+1); at+=3;
            if (len>n-at) {rc=-1;break;}
            if (tag==2) {
                if (rc!=-1 || len!=4 || marble_radio_u16(p+at)>1 ||
                    !!marble_radio_u16(p+at)!=!!marble_radio_u16(p+at+2)) {rc=-1;break;}
                rc=int(marble_radio_u16(p+at+2));
            }
            at+=len;
        }
    }
    const unsigned i=r.inflight-1;
    v[6+i]=rc; v[8+i]=v[8+i]+1;
    r.inflight=0;
    mrScan(now); // Only a new 0x2f + 0x47 may prove readiness.
}
static void mrPoll() {
    auto &r=ms.recovery;
    if ((!r.fastUntil && !r.inflight) || !mrPeer()) return;
    const auto now=mft_ms();
    if (r.inflight && int32_t(now-r.deadline)>=0) {
        native_xigua_reinsert[5+r.inflight]=-ETIMEDOUT; r.inflight=0;
    }
    if (!r.fastUntil || int32_t(now-r.fastUntil)>=0) {r.fastUntil=0;return;}
    if (int32_t(now-r.next)<0 || gTxCount || radioPeers[1].waiting || ms.waiting) return;
    r.next=now+1000; ms.next=now;
    queryRadio(true);
}
