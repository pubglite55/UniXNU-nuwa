/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* One IPv4 bearer on the existing bridge and packet interface. */
namespace {
#ifndef QCOM_WDS_SET_ATTACH_PROFILE_DEFINED
#define QCOM_WDS_SET_ATTACH_PROFILE_DEFINED 1
constexpr uint16_t kWdsSetAttachProfile = 0x00c8;
#endif
constexpr uint32_t kRatRetryDelayMs=3000;
constexpr unsigned kRatRetryLimit=2;
constexpr unsigned kQmiCallFailed=14;
constexpr unsigned kVerboseCm=3;
constexpr int kCmUeRatChange=1014;
struct EmbeddedBearer {
    QmWdsSession session;
    uint64_t epoch;
    uint32_t last_publish;
    uint32_t retry_after;
    unsigned start_retries;
    bool admitted,closing,closed,published;
    int error;
};
EmbeddedBearer bb_embedded;
void bb_embedded_withdraw_ifnet();
bool bb_embedded_active();
bool bb_attach_before_bearer(uint32_t now);
bool bb_embedded_selected() { return native_xigua_wds[0]!=0; }

bool bb_embedded_host_allowed(uint32_t service,const uint8_t *sdu,unsigned bytes)
{
    if(!bb_embedded_selected()||service!=CBD_SVC_WDS||bytes<7||sdu[0]!=0)return true;
    switch(cbd_rd16(sdu+3)){
    case 0x01: case 0x03: case 0x22: case 0x2a: case 0x2b: case QmWdsSettings:
    case 0x30: case 0x37: case QmWdsFamily: case 0x85: case 0x91:
    case QmWdsBindMux: case QmWdsBindSubscription: case QmWdsGetSubscription:
    case kWdsSetAttachProfile: case 0xcd:
    case 0x555b: case 0x5564:
        return true;
    default:
        return false;
    }
}

bool bb_embedded_reply(const cbq_result &r,uint32_t node,uint32_t peer,const uint8_t *sdu,unsigned bytes)
{
    auto &s=bb_embedded.session;
    if(!s.epoch||r.service!=CBD_SVC_WDS||r.local_port!=s.local)return false;
    if(bb_embedded.closed||!sdu||bytes<7||node!=s.node||peer!=s.port)return true;
    if(marbleMonitorReply(s,sdu,bytes))return true;
    if(sdu[0]==4){
        QmWdsPacketStatus status={};
        if(s.ready&&!qm_wds_packet_status_decode(0,sdu,bytes,&status)){
            if(status.state!=2||status.reconfigure)bb_embedded.closing=true;
        }
        return true;
    }
    const uint32_t now=bb_now_ms();
    const int rc=qm_wds_session_receive(&s,bb_embedded.epoch,bb_embedded.admitted,
        r.local_port,node,peer,sdu,bytes,now);
    if(rc!=QmUnrelated){
        printf("XIGUA embedded bearer: reply id=%x rc=%d remote=%u phase=%u ready=%u stopped=%u end=%u verbose=%u/%d\n",
            s.message,rc,s.last_reply.error,s.phase,s.ready,s.stopped,s.last_reply.call_end,
            s.last_reply.verbose_type,s.last_reply.verbose_reason);
        // The explicit RAT-change refusal means Start returned no handle.
        // Keep ambiguous timeouts and all other failures on the close path.
        if(rc==QmRemoteError&&s.message==QmWdsStart&&s.last_reply.error==kQmiCallFailed&&
           s.last_reply.verbose_type==kVerboseCm&&s.last_reply.verbose_reason==kCmUeRatChange&&
           !s.handle&&!s.started&&!s.uncertain&&!bb_embedded.closing&&
           bb_embedded.start_retries<kRatRetryLimit&&bb_cellular_has_time(now,kWdsSetupLeadMs+kRatRetryDelayMs)){
            bb_embedded.retry_after=now+kRatRetryDelayMs;
            ++bb_embedded.start_retries;
            printf("XIGUA embedded bearer: RAT-change retry=%u after=%u\n",
                bb_embedded.start_retries,bb_embedded.retry_after);
        }else if(rc&&!bb_embedded.error)bb_embedded.error=rc;
    }
    return true;
}

void bb_embedded_poll()
{
    if(!bb_embedded_selected()||bb_embedded.closed)return;
    const uint32_t now=bb_now_ms();
    auto &s=bb_embedded.session;
    const bool allow_setup=bb_cellular_has_time(now,kWdsSetupLeadMs);
    const cbq_server *peer=cbq_server_find(&bb_qmux,CBD_SVC_WDS);
    if(!s.epoch){
        if(!allow_setup){bb_embedded.closed=true;return;}
#if defined(XIGUA_COMMCENTER_NR_TRIAL)
        if(!bb_nr_ready())return;
#endif
        if(!peer||!bb_embedded.admitted||!bb_embedded.epoch||
           !bb_attach_before_bearer(now)||!marbleCanStart())return;
        int slot=cbq_client_alloc(&bb_qmux,CBQ_INTERNAL,CBD_SVC_WDS);
        if(slot<0){bb_embedded.error=ENOSPC;bb_embedded.closed=true;return;}
        QmWdsConfig config={};
        config.subscription=mdTarget(now);
        config.verified_data_subscription=uint8_t(config.subscription);
        mwdsCookie=mdCookie(config.subscription);
        config.endpoint_type=4;
        config.interface_number=1;
        config.mux_id=1;
        config.ip_family=4;
        config.technology_preference=1;
        config.call_type_present=1;
        config.call_type=1;
        config.query_embedded_profile=1;
        int rc=qm_wds_session_begin(&s,&config,bb_embedded.epoch,CBQ_PORT_BASE+(unsigned)slot,
            peer->node,peer->port,(uint16_t)(mwdsFirstTxn()+bb_embedded.start_retries*32),now);
        if(!rc)rc=qm_wds_session_require_connected(&s);
        if(rc){bb_embedded.error=rc;bb_embedded.closed=true;return;}
        printf("XIGUA embedded bearer: IPv4 mux 1 on verified data subscription\n");
    }
    if(!bb_embedded.admitted||!peer||peer->node!=s.node||peer->port!=s.port||
       s.epoch!=bb_embedded.epoch){
        qm_wds_session_peer_lost(&s);
        bb_embedded.closed=true;
        printf("XIGUA embedded bearer: lost peer or epoch uncertain=%u\n",s.uncertain);
        return;
    }
    if(bb_embedded.retry_after){
        if(!allow_setup||!bb_embedded.admitted){
            bb_embedded.retry_after=0;
        }else{
            if(now<bb_embedded.retry_after||!marbleCanStart())return;
            cbq_client_free(&bb_qmux,s.local-CBQ_PORT_BASE);
            s={};
            bb_embedded.retry_after=0;
            return;
        }
    }
    qm_wds_session_tick(&s,bb_embedded.epoch,1,now);
    constexpr unsigned needed=QmWdsV4Address|QmWdsV4Gateway|QmWdsV4Mask|QmWdsV4Dns1|QmWdsMtu;
    if(s.ready&&((s.settings.present&needed)!=needed||s.settings.mtu<1280||s.settings.mtu>CBP_MTU))
        bb_embedded.error=EINVAL;
    if(!bb_cellular_has_time(now,kWdsStopLeadMs)||s.failed||bb_embedded.error||
       ((s.ready||s.phase==QmWdsSessionStart)&&!marbleDataLive(s.config.subscription)))
        bb_embedded.closing=true;
    if(s.phase==QmWdsSessionStart&&!s.pending&&!bb_cellular_has_time(now,kWdsStopLeadMs+60000))
        bb_embedded.closing=true;
    if(bb_embedded.closing&&!s.pending){
        if(s.handle&&!s.stop_attempted){
            if(qm_wds_session_stop(&s,bb_embedded.epoch,1,now))bb_embedded.closed=true;
        }else{
            bb_embedded.closed=true;
        }
    }
    if(bb_embedded.closed){
        printf("XIGUA embedded bearer: closed stopped=%u handle=%u uncertain=%u error=%d\n",
            s.stopped,s.handle!=0,s.uncertain,bb_embedded.error?bb_embedded.error:s.result);
        return;
    }
    if(bb_embedded_active()){
        marbleMonitor(s,now);
        return;
    }
    if(s.phase==QmWdsSessionStart && !s.pending && mdTarget(now)!=s.config.subscription)return;
    uint8_t request[160];
    const unsigned bytes=(unsigned)qm_wds_session_next(&s,bb_embedded.epoch,1,now,request,sizeof request);
    if(!bytes)return;
    const bool queued=bb_queue_tx(s.local,s.node,s.port,request,bytes);
    qm_wds_session_sent(&s,bb_embedded.epoch,1,queued?0:ENOSPC,now);
    printf("XIGUA embedded bearer: request id=%x queued=%u\n",s.message,queued);
}

bool bb_embedded_active()
{
    return bb_embedded.session.ready&&!bb_embedded.closing&&!bb_embedded.closed&&bb_embedded.admitted;
}

}
