// SPDX-License-Identifier: BSD-2-Clause-Patent
// Owned exclusively by the MPSS worker. This client sends only UIM Get
// Slot Status. It cannot change provisioning, power, DDS or the slot map.
constexpr uint32_t kSimPort=kRadioPort+5;
struct MarbleReinsert {
    struct Slot { bool healthy,removed,attempted; uint32_t since,until; } slot[2];
    uint32_t next,fastUntil,deadline;
    uint16_t txn;
    uint8_t inflight,vacantMask;
};
struct MarbleSimMonitor {
    MarbleReinsert recovery;
    // Track physical emptiness separately from unknown or PIN-locked cards.
    // This survives transient logical refreshes but never a UIM epoch reset.
    uint8_t emptyMask;
    uint64_t insertedCookie[2];
    MarbleSockets sockets;
    MarbleSimCards cards;
    uint64_t epoch;
    uint32_t node,port,next,deadline;
    uint16_t txn;
    bool waiting;
};
static MarbleSimMonitor ms;
// A retained socket is only evidence of continuity, never a READY route.
// Invalidate its generation on removal, remap, lock or loss of the UIM peer,
// even if a replacement reaches READY before the bridge polls again.
extern "C" {
volatile uint64_t native_xigua_socket_cookie[2],native_xigua_confirmed_empty[2];
volatile uint32_t native_xigua_nas_starting;
}
static void msContinuity(unsigned sub,unsigned route) {
    auto *word=native_xigua_socket_cookie+sub;
    const uint64_t old=__atomic_load_n(word,__ATOMIC_RELAXED);
    const unsigned prior=uint32_t(old),physical=prior>>8,logical=prior&255;
    if (!route && physical && physical<=ms.sockets.count && logical && logical<=ms.cards.count) {
        const auto &s=ms.sockets.slot[physical-1];
        const auto &line=ms.cards.line[logical-1];
        const bool refreshing=!s.presence && !s.logical && !s.active;
        const bool same=s.presence==2 && s.active && s.logical==logical;
        if ((same || refreshing) && line.card==1 && line.subscription==sub+1 &&
            line.type==2 && (line.state==MsWaiting || line.state==MsReady))
            return;
    }
    if (route!=prior)
        __atomic_store_n(word,(((old>>32)+1)<<32)|route,__ATOMIC_RELEASE);
}
static void msPublish() {
    auto *v=native_xigua_sim_slots;
    v[7]=ms.sockets.count;
    v[8]=ms.cards.count;
    v[9]=ms.cards.readyMask;
    unsigned present=0,ready=0;
    for (unsigned i=0;i<2;++i) {
        const auto &s=ms.sockets.slot[i];
        const auto line=msSocket(ms.sockets,ms.cards,i);
        auto *r=v+12+10*i;
        r[0]=s.presence; r[1]=s.active; r[2]=s.logical;
        r[3]=line.subscription; r[4]=line.state;
        r[5]=line.logical?int(line.card):-1;
        r[6]=line.logical?int(line.error):-1;
        r[7]=line.type; r[8]=line.app;
        r[9]=line.state==MsReady;
        if (s.presence==2) present|=1u<<i;
        if (line.state==MsReady) ready|=1u<<i;
        const auto &logical=ms.cards.line[i];
        auto *l=v+32+4*i;
        l[0]=logical.logical?int(logical.card):-1;
        l[1]=logical.logical?int(logical.error):-1;
        l[2]=logical.subscription; l[3]=logical.state;
    }
    v[10]=present; v[11]=ready;
    // Only a physically present, initializing second USIM can defer a bind.
    const auto second=msSocket(ms.sockets,ms.cards,1);
    const bool starting=second.logical==2 && second.card==1 && second.type==2 &&
        (!second.subscription || second.subscription==2) && second.state==MsWaiting &&
        (second.app==1 || second.app==4);
    // msObserve clears the old physical snapshot until Get Slot Status
    // answers. Never bind on that gap, but let an existing wait finish.
    const auto &line=ms.cards.line[1];
    const bool rechecking=__atomic_load_n(&native_xigua_nas_starting,__ATOMIC_RELAXED) &&
        ms.sockets.count>=2 && !ms.sockets.slot[1].presence && !ms.sockets.slot[1].logical &&
        line.card==1 && line.subscription==2 && line.state==MsReady;
    if (native_xigua_nas2[0]) {
        for (unsigned sub=0;sub<2;++sub) {
            const auto route=msRoute(ms.sockets,ms.cards,sub);
            msContinuity(sub,route);
            __atomic_store_n(&native_xigua_nas_routes[sub][0],int32_t(route),__ATOMIC_RELEASE);
        }
        __atomic_store_n(&native_xigua_nas_starting,unsigned(starting || rechecking),__ATOMIC_RELEASE);
    }
}
static void msDropCards() {
    auto *u=native_xigua_uim;
    u[3]=0; u[4]=0;
    for (unsigned i=5;i<11;++i) u[i]=-1;
    if (!native_xigua_sim_slots[0]) return;
    ms.cards={};
    msPublish();
}
static void msReset() {
    if (!native_xigua_sim_slots[0]) return;
    const auto txn=ms.txn;
    const auto nextTxn=ms.recovery.txn;
    ms={}; ms.txn=txn; ms.recovery.txn=nextTxn;
    native_xigua_uim[2]=0;
    msDropCards();
}
static void msObserve(const MarbleSimCards &cards) {
    if (!native_xigua_sim_slots[0]) return;
    if (__builtin_memcmp(&cards,&ms.cards,sizeof cards)) {
        // Only withdraw changed mappings. A PIN transition on the second
        // card must not tear down the already verified primary client.
        for (auto &s:ms.sockets.slot) {
            if (!s.logical || s.logical>5) continue;
            const unsigned i=s.logical-1;
            if (__builtin_memcmp(&cards.line[i],&ms.cards.line[i],sizeof cards.line[i])) s={};
        }
        ms.next=mft_ms(); ms.waiting=false;
    }
    ms.cards=cards;
    msPublish();
}
static bool msTransition() {
    for (const auto &line:ms.cards.line)
        if (line.card==1 && line.state==MsWaiting) return true;
    return false;
}
static void msSample(const QmStatus &u) {
    auto *v=native_xigua_uim;
    v[0]=v[0]+1;
    // XiguaModemBaseband::baseband_poll admits the control bridge once.
    // An app can go READY -> personalizing -> READY while the same modem
    // and UIM peer are alive. Only live routes grant a subscription.
    if (!v[2]) v[2]=xigua_modem_uim_any_ready(&u,(unsigned)v[0]);
    const auto cards=msCards(u);
    msObserve(cards);
    // The existing data/voice owner is bound to GW 0 on logical slot 1.
    // A locked second card must not block it, or stand in for it.
    v[3]=native_xigua_sim_slots[0] ?
        (cards.line[0].subscription==1 && cards.line[0].state==MsReady) :
        xigua_modem_uim_any_ready(&u,0);
    v[4]=xigua_modem_uim_secondary_ready(&u);
    for (unsigned i=0;i<2;++i) {
        const unsigned gw=u.provisioning_index[2*i], app=gw&255;
        const bool valid=i<u.cards && (gw>>8)==i && app<u.application_count[i];
        v[5+3*i]=i<u.cards?u.card_state[i]:-1;
        v[6+3*i]=valid?u.application_type[i][app]:-1;
        v[7+3*i]=valid?u.application_state[i][app]:-1;
    }
}
extern "C" void marble_carrier_slot(uint64_t epoch,unsigned sub,unsigned route,
                                    uint64_t cookie,const uint8_t *ef,bool inserted);
static void msFinish(int rc,uint32_t now) {
    auto *v=native_xigua_sim_slots;
    ms.waiting=false;
    ms.next=now+(rc?30000:10000);
    v[3]=rc;
    if (rc) ms.sockets={};
    msPublish();
}
static void msReply(uint32_t node,uint32_t port,const uint8_t *p,unsigned n) {
    auto *v=native_xigua_sim_slots;
    if (!v[0]) return;
    const uint32_t now=mft_ms();
    if (!ms.waiting || node!=ms.node || port!=ms.port || ms.epoch!=xiguaEpoch ||
        node!=radioPeers[1].node || port!=radioPeers[1].port || int32_t(now-ms.deadline)>=0) {
        v[5]=v[5]+1; return;
    }
    MarbleSlotView view={};
    const int rc=msResponse(p,n,ms.txn,ms.sockets,&view);
    if (rc==-2) { v[5]=v[5]+1; return; }
    v[2]=v[2]+1;
    msFinish(rc,now);
    if (rc || !native_xigua_nas2[0]) return;
    for (unsigned i=0;i<ms.sockets.count && i<2;++i) {
        if (ms.sockets.slot[i].presence!=1) continue;
        // Publish only the generation confirmed empty by a matched physical
        // 0x47 reply. Invalid, unknown or locked UIM states never set this.
        const auto empty=__atomic_load_n(native_xigua_socket_cookie+i,__ATOMIC_ACQUIRE);
        if (empty && !uint32_t(empty))
            __atomic_store_n(native_xigua_confirmed_empty+i,empty,__ATOMIC_RELEASE);
        ms.emptyMask|=uint8_t(1u<<i);
        ms.insertedCookie[i]=0;
    }
    for (unsigned sub=0;sub<2;++sub) {
        const unsigned route=msRoute(ms.sockets,ms.cards,sub),physical=route>>8;
        if (!physical || physical>2) continue;
        const auto cookie=__atomic_load_n(native_xigua_socket_cookie+sub,__ATOMIC_ACQUIRE);
        if (uint32_t(cookie)!=route || !(cookie>>32)) continue;
        const unsigned i=physical-1;
        if ((ms.emptyMask&(1u<<i)) && route==0x101u*(sub+1)) {
            ms.insertedCookie[i]=cookie;
            ms.emptyMask&=uint8_t(~(1u<<i));
        }
        if (view.ef[i])
            marble_carrier_slot(ms.epoch,sub,route,cookie,view.ef[i],ms.insertedCookie[i]==cookie);
    }
}
static void msPoll() {
    auto *v=native_xigua_sim_slots;
    if (!v[0]) return;
    const auto &peer=radioPeers[1];
    const uint32_t now=mft_ms();
    if (ms.port && (ms.epoch!=xiguaEpoch || !peer.port || ms.node!=peer.node || ms.port!=peer.port))
        msReset();
    if (!peer.port || peer.node!=gRemoteNode) return;
    if (!ms.port) {
        ms.node=peer.node; ms.port=peer.port; ms.epoch=xiguaEpoch; ms.next=now;
    }
    if (ms.waiting) {
        if (int32_t(now-ms.deadline)>=0) { v[4]=v[4]+1; msFinish(-ETIMEDOUT,now); }
        return;
    }
    if (int32_t(now-ms.next)<0 || gTxCount) return;
    if (!++ms.txn) ++ms.txn;
    uint8_t req[7];
    const unsigned bytes=msRequest(ms.txn,req,sizeof req);
    if (!bytes || qrtrEmit(QCOM_QRTR_DATA,kSimPort,ms.node,ms.port,req,bytes)) {
        v[6]=v[6]+1; msFinish(-EIO,now); return;
    }
    ms.waiting=true; ms.deadline=now+3000; v[1]=v[1]+1;
}
