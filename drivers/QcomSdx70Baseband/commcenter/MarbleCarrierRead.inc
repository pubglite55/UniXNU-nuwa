// SPDX-License-Identifier: BSD-2-Clause-Patent
// One bounded, read-only UIM transaction per verified GW subscription.
// Never persist subscriber data. Only pass a decoded EF to the existing
// BSP activation owner under bb_lock, exactly as for a CommCenter read.
extern "C" { volatile uint32_t native_xigua_carrier_read[2][6]; }
struct McRead {
    uint64_t epoch,cookie;
    uint32_t generation,node,port,next,deadline,owner;
    uint16_t txn;
    unsigned attempts;
    bool pending;
};
static McRead mcReads[2];
static uint16_t mcSequence;
static bool mcOwnsRead(const McRead &q) {
    if (!q.owner || q.owner>bb_qmux.modem_slots) return false;
    const unsigned i=q.owner-1;
    const auto &c=bb_qmux.client[i];
    return c.used && c.service==CBD_SVC_UIM && c.channel==CBQ_INTERNAL &&
           bb_qmux.generation[i]==q.generation;
}
static void mcReleaseRead(McRead &q) {
    if (mcOwnsRead(q)) cbq_client_free(&bb_qmux,q.owner-1);
    q.owner=0;q.pending=false;
}
static bool mcReadCurrent(unsigned sub,const McRead &q) {
    return q.epoch==bb_native_control.epoch && q.cookie==mcCookie[sub] &&
        (q.cookie>>32) && uint32_t(q.cookie)==0x101u*(sub+1) && mcCurrent(sub) &&
        mcRegistered() && bb_slot_prov_ready[sub] && bb_iccid_known[sub] &&
        !bb_imsi_known[sub] && bb_nas_slot_registered(sub) &&
        xigua_baseband_control_context_ready(bb_native_control,bb_now_ms());
}
static void mcReadPoll() {
    const auto now=bb_now_ms();
    const auto *peer=cbq_server_find(&bb_qmux,CBD_SVC_UIM);
    for (unsigned sub=0;sub<2;++sub) {
        auto &q=mcReads[sub];
        auto *v=native_xigua_carrier_read[sub];
        if (q.epoch!=bb_native_control.epoch || q.cookie!=mcCookie[sub]) {
            mcReleaseRead(q);
            q={};
            q.epoch=bb_native_control.epoch;q.cookie=mcCookie[sub];
        }
        if (!peer || peer->instance || !mcReadCurrent(sub,q)) {mcReleaseRead(q);continue;}
        if (q.pending) {
            if (mcOwnsRead(q) && q.node==peer->node && q.port==peer->port && int32_t(now-q.deadline)<0) continue;
            mcReleaseRead(q);++v[3];
        }
        // Allow CommCenter's normal file reads to complete first.
        if (now-bb_iccid_time[sub]<2000 || q.attempts>=2 ||
            (q.attempts && int32_t(now-q.next)<0) || mcSequence==UINT16_MAX) continue;
        ++q.attempts;q.next=now+6000;
        const int index=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,CBD_SVC_UIM);
        if (index<0) {++v[4];continue;}
        q.owner=unsigned(index)+1;q.generation=bb_qmux.generation[index];
        q.node=peer->node;q.port=peer->port;
        // Read Transparent, current primary/secondary GW session, MF/ADF USIM,
        // EF_IMSI offset zero, full file. No PIN operation or slot selection.
        const uint16_t txn=q.txn=++mcSequence;
        const uint8_t req[]={0,uint8_t(txn),uint8_t(txn>>8),0x20,0,22,0,
            1,2,0,uint8_t(2*sub),0, 2,7,0,7,0x6f,4,0,0x3f,0xff,0x7f,
            3,4,0,0,0,0,0};
        if (!bb_queue_tx(CBQ_PORT_BASE+unsigned(index),q.node,q.port,req,sizeof req)) {
            mcReleaseRead(q);++v[4];continue;
        }
        ++v[0];q.pending=true;q.deadline=now+3000;
    }
}
static bool mcReadReply(const cbq_result &r,uint32_t node,uint32_t port,const uint8_t *p,unsigned n) {
    if (r.channel!=CBQ_INTERNAL || r.service!=CBD_SVC_UIM || !p || n<7) return false;
    for (unsigned sub=0;sub<2;++sub) {
        auto &q=mcReads[sub];
        if (!q.pending || r.local_port!=CBQ_PORT_BASE+q.owner-1 || !mcOwnsRead(q)) continue;
        auto *v=native_xigua_carrier_read[sub];
        if (node!=q.node || port!=q.port || p[0]!=2 || cbd_rd16(p+3)!=CBD_UIM_READ_TRANSPARENT ||
            cbd_rd16(p+1)!=q.txn) return true;
        mcReleaseRead(q);
        if (!mcReadCurrent(sub,q) || int32_t(bb_now_ms()-q.deadline)>=0 ||
            !mwds_unique(p,n) || cbd_rd16(p+5)!=n-7) {++v[3];return true;}
        const auto *result=mwds_field(p,n,2,4);
        uint32_t size=0;const auto *card=cbd_find(p,n,0x10,&size);
        uint8_t ef[9]={},value[CBD_IMSI_BYTES]={};
        const bool valid=result && !cbd_rd32(result) && (!card || (size==2 && card[0]==0x90 && !card[1])) &&
            cbd_uim_read_content(p,n,ef,sizeof ef)==sizeof ef && ef[0]==8 &&
            cbd_imsi_from_ef(ef,sizeof ef,value);
        if (valid) {
            memcpy(bb_imsi[sub],value,sizeof value);bb_imsi_known[sub]=1;
            mcCount(6+sub);++v[1];bb_activation_indicate(true);
        } else ++v[2];
        for (volatile auto &x:ef) x=0;
        for (volatile auto &x:value) x=0;
        return true;
    }
    return false;
}
