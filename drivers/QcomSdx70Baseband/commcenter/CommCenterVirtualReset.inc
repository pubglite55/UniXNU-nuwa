/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The Apple-facing reset retires its virtual transport under bb_lock. */
namespace {
constexpr unsigned kVirtualResetLimit=3;
unsigned bb_virtual_resets;

bool bb_virtual_reset(const cbq_result &r,const uint8_t *sdu){
    if(r.service!=2||r.channel>=CBQ_CHANNELS||r.len!=11||sdu[0]!=0||
       cbd_rd16(sdu+3)!=0x2e||cbd_rd16(sdu+5)!=4||sdu[7]!=1||
       cbd_rd16(sdu+8)!=1||sdu[10]!=4)return false;
    if(bb_virtual_resets>=kVirtualResetLimit||bb_sahara.state!=CBS_FINISHED)return false;
    for(unsigned i=0;i<bb_qmux.modem_slots;++i){
        const auto &pdp=bb_pdp_clients[i];
        if(pdp.active||pdp.handle||pdp.start_pending||pdp.stop_pending)return false;
    }

    const uint32_t n=cbq_private_answer(sdu,r.service,r.cid,0,nullptr,0,bb_out,sizeof bb_out);
    uint8_t sync[CBQ_HDR+CBQ_CTL_HDR];
    const uint32_t sync_n=cbq_ctl_sync_indication(sync,sizeof sync);
    if(!n||!sync_n)return false;
    const uint8_t *source[]={bb_out,sync,sync};
    bb_frame frames[]={{n,nullptr},{sync_n,nullptr},{sync_n,nullptr}};
    for(unsigned i=0;i<3;++i){
        frames[i].data=static_cast<uint8_t *>(IOMallocData(frames[i].len));
        if(!frames[i].data){
            for(unsigned j=0;j<i;++j)IOFreeData(frames[j].data,frames[j].len);
            return false;
        }
        memcpy(frames[i].data,source[i],frames[i].len);
    }

    bb_flush(CBH_QMUX1);
    bb_flush(CBH_QMUX2);
    bb_flush(CBH_SAHARA);
    bb_boot_image_sent=false;
    cbs_init(&bb_sahara,bb_sahara_images,sizeof bb_sahara_images/sizeof bb_sahara_images[0],0x10000);
    bb_act_known=0;
    unsigned retired=0;
    for(unsigned i=0;i<CBQ_MAX_CLIENTS;++i){
        const auto &client=bb_qmux.client[i];
        if(client.used&&client.channel<CBQ_CHANNELS){cbq_client_free(&bb_qmux,i);++retired;}
    }

    ++bb_virtual_resets;
    bb_trace_frame("to-host",r.channel+1,frames[0].data,frames[0].len);
    bb_enqueue_owned(r.channel?CBH_QMUX2:CBH_QMUX1,frames[0].data,frames[0].len);
    bb_enqueue_owned(CBH_QMUX1,frames[1].data,frames[1].len);
    bb_enqueue_owned(CBH_QMUX2,frames[2].data,frames[2].len);
    printf("XIGUA baseband virtual reset: cycle=%u retired=%u\n",bb_virtual_resets,retired);
    return true;
}
}

extern "C" const uint32_t xigua_commcenter_virtual_reset_version=1;
