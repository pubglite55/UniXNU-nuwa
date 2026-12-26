// SPDX-License-Identifier: BSD-2-Clause-Patent
// Serialized by bb_lock at xigua's carrier and peer dispatch points.
#include "MarblePdc.h"
extern "C" { volatile uint32_t native_xigua_refresh[16]; }
static marble_pdc::Cache mpCache;
static marble_pdc::Client mpClient(const cbq_result &r,unsigned peer) {
    const unsigned slot=r.local_port-CBQ_PORT_BASE;
    const auto gen=slot<bb_qmux.modem_slots?bb_qmux.generation[slot]:0;
    return {bb_native_control.epoch,r.node,peer,r.local_port,gen,r.channel,r.cid};
}
static void mpClear() {
    mpCache.clear();
    ++native_xigua_refresh[10];
}
static bool mpRequest(const cbq_result &r,const uint8_t *p) {
    if (r.service!=0x24u) return false;
    if (!marblePdcActivate(r,p)) {
        // Selection, load, deletion and all unknown PDC operations invalidate
        // prior proofs, even if a subsequent modem response might fail.
        mpClear();return false;
    }
    auto *v=native_xigua_refresh;
    ++v[r.channel];
    const auto c=mpClient(r,r.port);
    const auto now=bb_now_ms();
    marble_pdc::Message req={};
    v[11]=r.len;
    if (req.decode(p,r.len) && mwds_field(p,r.len,1,4) &&
        xigua_baseband_control_context_ready(bb_native_control,now)) {
        if (req.tokenOffset) ++v[12];
        if (auto *e=mpCache.match(c,req,now)) {
            // The modem already acknowledged and completed the same request
            // in this control epoch. Restore only the caller's correlation IDs.
            uint8_t reply[80],event[80];
            const auto n=e->ack.frame(r,req,2,cbd_rd16(p+1),reply,sizeof reply);
            const auto m=e->done.frame(r,req,4,0,event,sizeof event);
            if (n && m) {
                const auto ch=r.channel?CBH_QMUX2:CBH_QMUX1;
                bb_push(ch,reply,n);
                bb_push(ch,event,m);
                ++v[7];return true;
            }
            ++v[9];
        } else if (bb_queue_tx(r.local_port,r.node,r.port,p,r.len)) {
            ++v[2];
            if (!mpCache.record(c,req,cbd_rd16(p+1),now)) ++v[8];
            return true;
        } else ++v[9];
    } else ++v[8];
    const auto n=cbq_private_unsupported(p,r.service,r.cid,bb_out,BB_FRAME_MAX);
    if (n) bb_push(r.channel?CBH_QMUX2:CBH_QMUX1,bb_out,n);
    return true;
}
static void mpObserve(const cbq_result &r,uint32_t peer,const uint8_t *p,unsigned n) {
    if (r.service!=0x24 || !p || n<7) return;
    if (cbd_rd16(p+3)!=0x27) {mpClear();return;}
    auto *v=native_xigua_refresh;
    const bool ack=p[0]==2;
    ++v[ack?3:4];v[ack?13:14]=n;
    const auto result=mpCache.observe(mpClient(r,peer),p,n,bb_now_ms());
    if (result==marble_pdc::Cache::Confirmed) ++v[5];
    if (result==marble_pdc::Cache::Invalid) ++v[6];
    if (result==marble_pdc::Cache::Ignored) ++v[15];
}
