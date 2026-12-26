// SPDX-License-Identifier: BSD-2-Clause-Patent
// One ordinary bearer follows the modem-confirmed default subscription.
// All session mutations are made by the MPSS worker under the bridge lock.
#include "../ims/QcomModemWdsSession.h"
#include "MarbleWdsStats.h"
extern "C" {
extern volatile int32_t native_xigua_wds[32],native_radio_status[4][8],native_xigua_uim[11],native_xigua_nas[16];
extern volatile uint32_t native_xigua_wan[30],native_xigua_timers[12];
extern volatile int32_t native_xigua_lte[8],native_xigua_pref[8],native_xigua_packets[20],native_xigua_auto[8];
void marble_wan_publication(unsigned);
}
constexpr unsigned CBP_MTU=QCOM_BASEBAND_PDP_MTU;
constexpr unsigned kWdsStopLeadMs=10000,kWdsSetupLeadMs=80000;
static bool bb_cellular_has_time(uint32_t now,unsigned need) {
    (void)now;
    return xigua_baseband_control_context_has_margin(bb_native_control,bb_now_ms64(),need)!=0;
}
static bool marbleTransport(unsigned now) {
    return xigua_baseband_control_context_ready(bb_native_control,now) &&
        cbd_format_ready(&bb_data) && native_xigua_wan[1]==5 && !native_xigua_wan[2] &&
        native_xigua_wan[3]==(native_xigua_timers[0]?22u:18u) &&
        (!native_xigua_timers[0] || (native_xigua_timers[7] && native_xigua_timers[11])) && native_xigua_wan[7]==2 && native_xigua_wan[8]==2;
}
static bool marbleRegistered() {
    const auto *d=native_radio_status[0],*r=native_radio_status[2];
    return d[1] && !d[2] && !d[3] && r[1] && !r[2] && r[3]==1 && r[5]==1 &&
        native_xigua_uim[3]==1 && native_xigua_uim[5]==1 && native_xigua_uim[6]==2 &&
        native_xigua_uim[7]==7 && native_xigua_nas[3] && native_xigua_control[10] &&
        !native_xigua_control[11] && !native_xigua_control[18];
}
#include "MarbleTelephony.inc"
#include "MarbleDds.inc"
static uint64_t mwdsCookie;
extern "C" {extern volatile int32_t native_xigua_reinsert[16]; extern volatile uint32_t native_xigua_carrier[16];}
static int32_t mwdsTrayGeneration[2];
#include "MarbleBearerRecovery.h"
static unsigned mwdsStableAt,mwdsStableReset,mwdsRestarts;
static uint64_t mwdsStableCookie;
static bool marbleDataSettled(unsigned sub,unsigned now) {
    if (!native_xigua_dds[0]) return true;
    const unsigned reset=native_xigua_abp[5];
    const auto cookie=mdCookie(sub);
    if (!cookie || !mdReady(sub) || native_xigua_abp[11]!=reset || native_xigua_abp[12] ||
        native_xigua_control[11] || native_xigua_control[18]) {
        mwdsStableCookie=0;return false;
    }
    if (cookie!=mwdsStableCookie || reset!=mwdsStableReset) {
        mwdsStableAt=now;mwdsStableReset=reset;mwdsStableCookie=cookie;
    }
    // The second SIM can be ready between two carrier activation resets.
    // The primary already requires consecutive radio samples.
    return sub==1 || now-mwdsStableAt>=3000;
}
static bool marbleDataLive(unsigned sub) {
    if (!native_xigua_dds[0]) return marbleRegistered();
    if (!mwdsCookie || mwdsCookie!=mdCookie(sub)) return false;
    if (sub==1) return marbleRegistered();
    const auto *d=native_radio_status[0];
    return sub==2 && d[1] && !d[2] && !d[3] && native_xigua_control[10] &&
        !native_xigua_control[11] && !native_xigua_control[18] && native_xigua_nas2[3];
}
static bool marbleCanStart() {
    const unsigned target=mdTarget(bb_now_ms());
    if (!marbleDataSettled(target,bb_now_ms()) || !target || (native_xigua_dds[0] && mdBusy())) return false;
    auto *a=native_xigua_auto;
    if (a[0] && target==1) {
        const auto *r=native_radio_status[2];
        const bool valid=marbleRegistered() && ((r[7]==12 && native_xigua_nas[8]==2) ||
            (r[7]==8 && native_xigua_nas[7]==2));
        a[1]=r[1];a[2]=r[7];a[3]=valid;
        if (!valid) {a[4]=0;a[7]=0;return false;}
        if (a[5]!=r[1]) {
            a[4]=a[6]==r[7] && a[4]>0 && a[5]+1==r[1]?2:1;
            a[5]=r[1];a[6]=r[7];
        }
        a[7]=a[4]>=2;
        if (!a[7]) return false;
    }
    auto *lte=native_xigua_lte;
    if (lte[0] && !native_xigua_nas2[0]) {
        const auto *r=native_radio_status[2];
        lte[4]=r[1];lte[5]=r[7];lte[6]=native_xigua_nas[7];
        lte[7]=lte[1] && native_xigua_pref[6] && r[1]>lte[2] && r[7]==8 &&
            native_xigua_nas[7]==2 && native_xigua_nas[8]!=2 && marbleRegistered();
        if (!lte[7]) return false;
    }
    if ((target==1 && !marbleRegistered()) || native_radio_status[3][2] || native_radio_status[3][3]!=1) return false;
    if (target==2 && (!native_xigua_control[10] || native_xigua_control[11] || native_xigua_control[18] ||
        !native_radio_status[0][1] || native_radio_status[0][2] || native_radio_status[0][3])) return false;
    // CommCenter opens WDS observers during registration. Like xigua's
    // embedded owner, permit observers while retaining exclusive Start/Stop.
    for (unsigned i=0;i<bb_qmux.modem_slots;++i) {
        const auto &c=bb_qmux.client[i];
        if (!c.used || c.service!=CBD_SVC_WDS || c.channel==CBQ_INTERNAL) continue;
        const auto &p=bb_pdp_clients[i];
        if (bb_pdp_owners[i]==1u+c.cid+(unsigned(c.channel)<<8) &&
            (p.active || p.handle || p.start_pending || p.stop_pending)) return false;
    }
    return true;
}
static uint16_t mwdsStatsTxn=0x5000;
static unsigned mwdsStatsDeadline;
static void marbleStatsPoll(QmWdsSession &s,unsigned now) {
    auto *v=native_xigua_packets;
    if (!v[0] || !s.ready || s.failed || s.pending) return;
    if (mwdsStatsDeadline) {
        if (int32_t(now-mwdsStatsDeadline)<0) return;
        v[4]=v[4]+1;mwdsStatsDeadline=0;
    }
    const int32_t check=native_xigua_wds[24];
    // Once settled, sample every minute. A late response is rejected
    // independently of the connection status monitor.
    if (!check || v[5]==check || !(check&1) || (check>48 && check-v[5]<12) ||
        mwdsStatsTxn==0x6fff) return;
    v[5]=check;
    uint8_t req[14]={};
    const auto n=marbleStatsRequest(req,sizeof req,++mwdsStatsTxn);
    if (n && bb_queue_tx(s.local,s.node,s.port,req,n)) {
        v[1]=v[1]+1;mwdsStatsDeadline=now+3000;
    } else v[3]=ENOSPC;
}
static bool marbleStatsReply(const uint8_t *p,unsigned n) {
    if (!mwdsStatsDeadline || n<7 || p[0]!=2 || cbd_rd16(p+1)!=mwdsStatsTxn ||
        cbd_rd16(p+3)!=0x24) return false;
    auto *v=native_xigua_packets;
    MarbleWdsStats stats={};
    int rc=marbleStatsDecode(p,n,mwdsStatsTxn,stats);
    if (int32_t(bb_now_ms()-mwdsStatsDeadline)>=0) rc=ETIMEDOUT;
    mwdsStatsDeadline=0;v[2]=v[2]+1;v[3]=rc;
    if (!rc) {
        v[6]=int32_t(stats.fields);
        for (unsigned i=0;i<8;++i) v[7+i]=int32_t(stats.packets[i]);
        for (unsigned i=0;i<4;++i) v[15+i]=int32_t(stats.bytes[i]);
        const unsigned bound=native_xigua_wds[9];
        v[19]=bound==2?native_xigua_nas_routes[1][6]:native_radio_status[2][7];
        native_xigua_dds[22]=bound;
    }
    return true;
}
static uint16_t mwdsMonitorTxn=0x8100;
static unsigned mwdsMonitorDeadline,mwdsMonitorNext;
static void marbleMonitor(QmWdsSession &s,unsigned now) {
    if (mwdsMonitorDeadline) {
        if (int32_t(now-mwdsMonitorDeadline)>=0) mwds_fail(&s,ETIMEDOUT);
        return;
    }
    marbleStatsPoll(s,now);
    if (int32_t(now-mwdsMonitorNext)<0 || mwdsMonitorTxn==UINT16_MAX) return;
    uint8_t request[7];
    cbd_request(request,++mwdsMonitorTxn,QmWdsStatus,0);
    if (bb_queue_tx(s.local,s.node,s.port,request,sizeof request)) mwdsMonitorDeadline=now+5000;
    else mwds_fail(&s,ENOSPC);
}
static bool marbleMonitorReply(QmWdsSession &s,const uint8_t *p,unsigned n) {
    if (marbleStatsReply(p,n)) return true;
    if (!mwdsMonitorDeadline || p[0]!=2 || cbd_rd16(p+1)!=mwdsMonitorTxn ||
        cbd_rd16(p+3)!=QmWdsStatus) return false;
    QmWdsPacketStatus status={};
    const auto *result=mwds_field(p,n,2,4);
    if (int32_t(bb_now_ms()-mwdsMonitorDeadline)>=0 || !result || cbd_rd32(result) ||
        qm_wds_packet_status_decode(mwdsMonitorTxn,p,n,&status) || status.state!=2) {
        s.connection=status.state;mwds_fail(&s,ENETDOWN);
    } else native_xigua_wds[24]=native_xigua_wds[24]+1;
    mwdsMonitorDeadline=0;mwdsMonitorNext=bb_now_ms()+5000;return true;
}
extern "C" {
extern volatile uint32_t native_xigua_abp[24];
volatile uint32_t native_xigua_recovery[4];
}
static uint32_t mwdsReopens,mwdsGeneration,mwdsReset,mwdsClosedAt;
static bool mwdsSwitching;
static uint16_t mwdsFirstTxn() {
    // Distinct from periodic packet statistics and status transactions.
    return uint16_t(mwdsReopens<16?0x7900+mwdsReopens*128:0x1000+(mwdsReopens-16)*128);
}
#include "MarbleEmbedded.inc"
// Xigua's one-shot owner remains authoritative until a confirmed STOP.
// Re-arm after an ABP reset or a verified DDS change with a clean teardown.
// The new request range cannot overlap any delayed reply or RAT retry.
static void marbleWdsRecover(unsigned now,bool canStart) {
    auto &b=bb_embedded;
    auto &s=b.session;
    if (!s.epoch || s.epoch!=b.epoch || !b.admitted) return;
    const unsigned slot=s.local-CBQ_PORT_BASE;
    const auto *peer=cbq_server_find(&bb_qmux,CBD_SVC_WDS);
    if (slot>=bb_qmux.modem_slots || bb_qmux.generation[slot]!=mwdsGeneration ||
        !bb_qmux.client[slot].used || bb_qmux.client[slot].channel!=CBQ_INTERNAL ||
        bb_qmux.client[slot].service!=CBD_SVC_WDS ||
        !peer || peer->node!=s.node || peer->port!=s.port) return;
    const unsigned target=mdTarget(now);
    if (!mwdsSwitching && native_xigua_dds[0] && target && target!=s.config.subscription &&
        !mdBusy() && !s.failed && !s.uncertain && !b.error && mwdsReopens<143 &&
        bb_cellular_has_time(now,kWdsSetupLeadMs)) {
        mwdsSwitching=true;++native_xigua_dds[19];
        mwdsMonitorDeadline=mwdsStatsDeadline=0;
        b.closing=true;
    }
    if (s.phase==QmWdsSessionVerifyStop) {
        if (mwds_verify_stop(s,b.epoch,true,now,[&](const uint8_t *p,unsigned n) {
            return bb_queue_tx(s.local,s.node,s.port,p,n)?0:ENOSPC;
        })) ++native_xigua_recovery[0];
        return;
    }
    if (!b.closed || !b.closing || b.published || b.error || s.failed ||
        !mdReleased(s,mwdsSwitching) || native_xigua_service[1] ||
        mwdsReopens>=143 || !bb_cellular_has_time(now,kWdsSetupLeadMs)) return;
    if (!mwdsClosedAt) {
        mwdsClosedAt=now;
        // A clean NO_EFFECT + disconnected status can arrive after ABP
        // already reported alive. Require a new GET and stable route.
        if (native_xigua_dds[0]) { mdRefresh();mwdsStableCookie=0; }
        native_xigua_auto[4]=native_xigua_auto[7]=0;
        native_xigua_auto[5]=native_radio_status[2][1];
        ++native_xigua_recovery[1];
        return;
    }
    if (!canStart || now-mwdsClosedAt<(mwdsSwitching?500u:3000u)) return;
    if (!mwdsSwitching) {
        if (native_xigua_abp[11]!=native_xigua_abp[5] || native_xigua_abp[12]) return;
        if (native_xigua_abp[5]==mwdsReset) {
            if (!native_xigua_dds[0] || !target || target>2 || target!=s.bound ||
                (mwdsRestarts>=2 && mwdsCookie==mdCookie(target)) || now-mwdsClosedAt<5000) return;
            // A clean STOP retires the old handle. Require a new modem DDS
            // read, a stable registered route and an observed tray cycle
            // before allocating a new client for a different socket cookie.
            if (!marbleBearerGeneration(target,mwdsCookie,mdCookie(target),
                mwdsTrayGeneration[target-1],native_xigua_reinsert[9+target],
                native_xigua_carrier[3],now-mwdsStableAt)) return;
            // Count failures per generation. A verified new tray is a new session.
            if (mwdsCookie!=mdCookie(target)) mwdsRestarts=0;
            ++mwdsRestarts;
        }
    }
    if (mwdsSwitching) { ++native_xigua_dds[20];mwdsSwitching=false; }
    cbq_client_free(&bb_qmux,slot);
    b={};b.admitted=true;b.epoch=bb_native_control.epoch;
    mwdsClosedAt=mwdsMonitorDeadline=mwdsMonitorNext=mwdsStatsDeadline=0;
    for (unsigned i=1;i<20;++i) native_xigua_packets[i]=0;
    native_xigua_wds[24]=0;native_xigua_dds[22]=native_xigua_dds[23]=0;
    native_xigua_recovery[2]=++mwdsReopens;
}
static void marbleWdsPoll() {
    auto *v=native_xigua_wds;
    if (!v[0]) return;
    auto &b=bb_embedded;
    const auto &s=b.session;
    const unsigned now=bb_now_ms();
    b.epoch=bb_native_control.epoch;
    b.admitted=marbleTransport(now);
    mdPoll(now,b.admitted);
    v[1]=b.admitted;v[2]=s.epoch?marbleDataLive(s.config.subscription):marbleRegistered();v[3]=marbleCanStart();
    marbleWdsRecover(now,v[3]);
    const bool fresh=!s.epoch;
    bb_embedded_poll();
    if (fresh && s.epoch && s.local-CBQ_PORT_BASE<bb_qmux.modem_slots) {
        for (unsigned i=0;i<2;++i) mwdsTrayGeneration[i]=native_xigua_reinsert[10+i];
        ++native_xigua_dds[21];
        mwdsGeneration=bb_qmux.generation[s.local-CBQ_PORT_BASE];
        mwdsReset=native_xigua_abp[5];
        native_xigua_recovery[3]=mwdsReset;
    }
    if (s.ready && !b.closing && native_xigua_service[1]) {
        native_xigua_dds[23]=native_xigua_service[2];
        if (v[24]>=6) mwdsRestarts=0;
    }
    v[4]=s.phase;v[5]=s.message;v[6]=s.pending;v[7]=s.requests;v[8]=s.replies;
    v[9]=s.bound;v[10]=s.profile!=0;v[11]=s.connection;v[12]=s.handle!=0;
    v[13]=s.last_reply.error;v[14]=s.last_reply.call_end;v[15]=s.last_reply.verbose_type;
    v[16]=s.last_reply.verbose_reason;v[17]=s.settings.present;v[18]=s.settings.mtu;
    v[19]=s.ready;v[20]=s.uncertain;v[21]=b.error?b.error:s.result;
    v[22]=b.closed;v[23]=b.start_retries;v[28]=s.stopped;v[29]=s.stop_attempted;
    v[30]=s.failed;v[31]=b.closing;
}
namespace {
void bb_embedded_publish(uint32_t index,uint64_t rx,uint64_t tx) {
    const bool ready=index && bb_embedded_active() && marbleTransport(bb_now_ms());
    marble_wan_publication(ready);
    native_xigua_wds[25]=(int32_t)index;native_xigua_wds[26]=(int32_t)rx;native_xigua_wds[27]=(int32_t)tx;
    bb_embedded.published=ready;
}
}
