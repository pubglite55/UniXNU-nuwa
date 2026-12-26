// SPDX-License-Identifier: BSD-2-Clause-Patent
// Observe only CommCenter's own Get MSISDN and EF_MSISDN reads. Never
// originate a request, cache digits or change the modem response.
static struct MarbleLineRead {
    uint32_t generation, sent;
    uint16_t transaction;
    bool pending;
} mlReads[CBQ_MAX_CLIENTS];
static void mlObserve(const cbq_result &r,const uint8_t *sdu,unsigned n) {
    if ((r.service!=2 && r.service!=CBD_SVC_UIM) || r.channel>=CBQ_CHANNELS ||
        !sdu || n<7 || !cbd_sdu_ok(sdu,n) || !mcClient(r)) return;
    const unsigned msg=cbd_rd16(sdu+3), slot=r.local_port-CBQ_PORT_BASE;
    auto &q=mlReads[slot];
    const bool dms=r.service==2;
    if (msg!=(dms?0x24u:0x21u)) return;
    uint32_t len=0;
    auto *stats=native_xigua_frames+(dms?4:8);
    if (sdu[0]==CBQ_QMI_REQUEST) {
        if (!dms) {
            const auto *file=cbd_find(sdu,n,2,&len);
            if (!file || len<3 || cbd_rd16(file)!=0x6f40) {
                if (q.transaction==cbd_rd16(sdu+1)) q={};
                return;
            }
        }
        q={bb_qmux.generation[slot],bb_now_ms(),cbd_rd16(sdu+1),true};
        ++stats[0];return;
    }
    if (sdu[0]!=CBQ_QMI_RESPONSE || !q.pending || q.transaction!=cbd_rd16(sdu+1)) return;
    q.pending=false;
    if (q.generation!=bb_qmux.generation[slot] || bb_now_ms()-q.sent>=10000u) return;
    if (cbd_error(sdu,n)) {++stats[3];return;}
    const auto *p=cbd_find(sdu,n,dms?1:0x11,&len);
    if (!p) {++stats[3];return;}
    if (!dms) {
        if (len<16 || cbd_rd16(p)!=len-2) {++stats[3];return;}
        // EF_MSISDN has a fixed fourteen-byte ADN footer after the alpha tag.
        const unsigned bytes=p[len-14];
        ++stats[bytes>=2 && bytes<=11 && p[len-12]!=0xff?1:2];
    } else {
        bool present=false;
        for (unsigned i=0;i<len;++i) if (p[i]>='0' && p[i]<='9') present=true;
        ++stats[present?1:2];
    }
}
