// SPDX-License-Identifier: BSD-2-Clause-Patent
// Missing shared component behind xigua's CommCenterEmbeddedBearer.inc.
// WDS v1 messages follow libqmi data/qmi-service-wds.json. No profile or
// subscription preference is written. Secondary data requires a matching DDS readback.
#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif
#include "../commcenter/QcomModem.h"
#include "../commcenter/MarbleDataPort.h"

enum : uint16_t {
    QmWdsStart=0x20,QmWdsStop=0x21,QmWdsStatus=0x22,QmWdsSettings=0x2d,
    QmWdsProfile=0x49,QmWdsFamily=0x4d,QmWdsBindMux=0xa2,
    QmWdsBindSubscription=0xaf,QmWdsGetSubscription=0xb0
};
enum : unsigned { QmWdsV4Address=1,QmWdsV4Gateway=2,QmWdsV4Mask=4,QmWdsV4Dns1=8,
                  QmWdsV4Dns2=16,QmWdsMtu=32,QmWdsIpFamily=64,QmWdsV6Address=128 };
enum : unsigned {
    QmWdsSessionIdle,QmWdsSessionMux,QmWdsSessionBind,QmWdsSessionGet,
    QmWdsSessionFamily,QmWdsSessionProfile,QmWdsSessionCheck,QmWdsSessionStart,
    QmWdsSessionConnected,QmWdsSessionRead,QmWdsSessionActive,QmWdsSessionStop,
    QmWdsSessionClosed,QmWdsSessionVerifyStop
};
struct QmWdsConfig {
    uint32_t subscription,endpoint_type,interface_number;
    uint8_t mux_id,ip_family,technology_preference,call_type_present,call_type,query_embedded_profile,profile_index,verified_data_subscription;
};
struct QmWdsPacketStatus { unsigned state,reconfigure; };
struct QmWdsReply { unsigned error,call_end,verbose_type;int verbose_reason; };
struct QmWdsNetwork {
    // WDS IPv4 fields, converted from little endian to host order once.
    uint32_t present,address,gateway,mask,dns1,dns2,mtu,family;
    // Byte arrays are network order for XiguaImsDcmBearer.inc.
    uint8_t ipv4[4],ipv6[16],prefix;
};
struct QmWdsSession {
    QmWdsConfig config;
    QmWdsReply last_reply;
    QmWdsNetwork settings;
    uint64_t epoch;
    uint32_t local,node,port,deadline,handle,phase,requests,replies,bound,connection;
    uint16_t transaction,message;
    uint8_t profile;
    int result;
    bool failed,pending,uncertain,started,ready,stop_attempted,stopped,require_connected;
};
static inline bool mwds_unique(const uint8_t *p,unsigned n) {
    if (!p || n<7 || n>8192 || cbd_rd16(p+5)!=n-7 || !cbd_sdu_ok(p,n)) return false;
    uint8_t seen[32]={};
    for (unsigned i=7;i<n;i+=3+cbd_rd16(p+i+1)) {
        const unsigned t=p[i];
        if (seen[t/8]&(1u<<(t%8))) return false;
        seen[t/8]|=(uint8_t)(1u<<(t%8));
    }
    return true;
}
static inline const uint8_t *mwds_field(const uint8_t *p,unsigned n,unsigned t,unsigned bytes) {
    uint32_t z=0;const auto *v=cbd_find(p,n,t,&z);
    return v && z==bytes?v:nullptr;
}
static inline int qm_wds_packet_status_decode(unsigned txn,const uint8_t *p,unsigned n,QmWdsPacketStatus *out) {
    if (!out || !mwds_unique(p,n) || cbd_rd16(p+3)!=QmWdsStatus ||
        (txn ? (p[0]!=2 || cbd_rd16(p+1)!=txn) : p[0]!=4)) return QmUnrelated;
    const auto *f=mwds_field(p,n,1,txn?1:2);
    if (!f || f[0]<1 || f[0]>4 || (!txn && f[1]>1)) return QmMalformed;
    *out={f[0],txn?0u:unsigned(f[1])};
    return 0;
}
static inline bool mwds_unicast(uint32_t a) {
    return (a>>24)>0 && (a>>24)!=127 && (a>>24)<224 && (a>>16)!=0xa9fe;
}
static inline bool mwds_settings(const uint8_t *p,unsigned n,QmWdsNetwork *out) {
    if (!out || !mwds_unique(p,n)) return false;
    QmWdsNetwork v={};
    struct Item { uint8_t tlv,flag;uint32_t *val; };
    const Item fields[]={{0x1e,QmWdsV4Address,&v.address},{0x20,QmWdsV4Gateway,&v.gateway},
        {0x21,QmWdsV4Mask,&v.mask},{0x15,QmWdsV4Dns1,&v.dns1},{0x16,QmWdsV4Dns2,&v.dns2},
        {0x29,QmWdsMtu,&v.mtu},{0x2b,QmWdsIpFamily,&v.family}};
    for (const auto &f:fields) {
        uint32_t z=0;const auto *d=cbd_find(p,n,f.tlv,&z);
        if (!d) continue;
        if (z!=(f.tlv==0x2b?1u:4u)) return false;
        *f.val=z==1?d[0]:cbd_rd32(d);v.present|=f.flag;
    }
    *out=v;
    return mwds_unicast(v.address) && mwds_unicast(v.gateway) && mwds_unicast(v.dns1) &&
        v.mask && !((~v.mask)&(~v.mask+1)) && v.mtu>=1280 && v.mtu<=1500 &&
        (!(v.present&QmWdsIpFamily) || v.family==4);
}
// DCM supplies an explicit IMS profile. No APN list or subscriber details
// leave the receive callback. The modem, not pdp_ip0, consumes this IP.
static inline bool mwds_ims_settings(const uint8_t *p,unsigned n,unsigned family,QmWdsNetwork *out) {
    if (!out || !mwds_unique(p,n) || (family!=4 && family!=6)) return false;
    const auto *f=mwds_field(p,n,0x2b,1);
    if (!f || *f!=family) return false;
    QmWdsNetwork v={};v.family=family;v.present=QmWdsIpFamily;
    if (family==6) {
        const auto *a=mwds_field(p,n,0x25,17);
        if (!a || !a[16] || a[16]>128 ||
            ((a[0]&0xe0)!=0x20 && (a[0]&0xfe)!=0xfc)) return false;
        for (unsigned i=0;i<16;++i) v.ipv6[i]=a[i];
        v.prefix=a[16];v.present|=QmWdsV6Address;
    } else {
        const auto *a=mwds_field(p,n,0x1e,4);
        if (!a || !mwds_unicast(v.address=cbd_rd32(a))) return false;
        for (unsigned i=0;i<4;++i) v.ipv4[i]=a[3-i];
        v.present|=QmWdsV4Address;
    }
    uint32_t z=0;
    if (const auto *m=cbd_find(p,n,0x29,&z)) {
        if (z!=4 || (v.mtu=cbd_rd32(m))<1280 || v.mtu>1500) return false;
        v.present|=QmWdsMtu;
    }
    *out=v;return true;
}
static inline int qm_wds_session_begin(QmWdsSession *s,const QmWdsConfig *c,uint64_t epoch,
        unsigned local,unsigned node,unsigned port,uint16_t txn,uint32_t) {
    if (!s || !c || s->epoch || !epoch || !local || !port || !txn || txn>=0xffe0 ||
        c->endpoint_type!=4 || c->interface_number!=1 ||
        c->technology_preference!=1 || !c->call_type_present || c->call_type!=1) return EINVAL;
    const bool data=((c->subscription==1 && c->verified_data_subscription<=1) ||
                     (c->subscription==2 && c->verified_data_subscription==2)) &&
        c->mux_id==1 && c->ip_family==4 && c->query_embedded_profile==1 && !c->profile_index;
    const bool ims=((c->subscription==1 && c->mux_id==5) ||
                    (c->subscription==2 && c->mux_id==6)) && (c->ip_family==6 || c->ip_family==4) &&
        !c->query_embedded_profile && c->profile_index && c->profile_index!=255;
    if (!data && !ims) return EINVAL;
    s->config=*c;s->epoch=epoch;s->local=local;s->node=node;s->port=port;
    s->transaction=txn-1;s->phase=QmWdsSessionMux;return 0;
}
static inline int qm_wds_session_require_connected(QmWdsSession *s) {
    if (!s || s->phase!=QmWdsSessionMux || s->pending) return EINVAL;
    s->require_connected=true;return 0;
}
static inline int mwds_fail(QmWdsSession *s,int rc) {
    if (s->pending && (s->message==QmWdsStart || s->message==QmWdsStop)) s->uncertain=true;
    s->ready=false;s->failed=true;s->pending=false;s->result=rc;return rc;
}
static inline void qm_wds_session_peer_lost(QmWdsSession *s) {
    if (s->handle) s->uncertain=true;
    mwds_fail(s,ENETDOWN);
}
static inline void qm_wds_session_tick(QmWdsSession *s,uint64_t epoch,unsigned admitted,uint32_t now) {
    if (!admitted || epoch!=s->epoch) qm_wds_session_peer_lost(s);
    else if (s->pending && int32_t(now-s->deadline)>=0) mwds_fail(s,ETIMEDOUT);
}
static inline int qm_wds_session_stop(QmWdsSession *s,uint64_t epoch,unsigned admitted,uint32_t) {
    if (!s || s->epoch!=epoch || !admitted || !s->handle || s->pending || s->stop_attempted ||
        s->uncertain) return EINVAL;
    s->phase=QmWdsSessionStop;s->ready=false;return 0;
}
static inline size_t qm_wds_session_next(QmWdsSession *s,uint64_t epoch,unsigned admitted,uint32_t,
                                         uint8_t *p,size_t room) {
    if (!s || s->epoch!=epoch || !admitted || s->pending || !p || room<28 || !s->require_connected ||
        s->transaction==UINT16_MAX || (s->failed && s->phase!=QmWdsSessionStop)) return 0;
    auto *t=p+7;uint32_t n=0;const auto &c=s->config;
    const auto add=[&](unsigned tag,uint8_t a){n+=cbd_tlv(t+n,21-n,tag,&a,1);};
    switch (s->phase) {
        case QmWdsSessionMux:
            s->message=QmWdsBindMux;n=cbd_tlv_endpoint(t,21,0x10);add(0x11,c.mux_id);break;
        case QmWdsSessionBind:
            s->message=QmWdsBindSubscription;n=cbd_tlv_u32(t,21,1,c.subscription);break;
        case QmWdsSessionGet:s->message=QmWdsGetSubscription;break;
        case QmWdsSessionFamily:s->message=QmWdsFamily;add(1,c.ip_family);break;
        case QmWdsSessionProfile: {
            const uint8_t embedded[]={0,0};s->message=QmWdsProfile;
            n=cbd_tlv(t,21,1,embedded,sizeof embedded);break;
        }
        case QmWdsSessionCheck:case QmWdsSessionConnected:s->message=QmWdsStatus;break;
        case QmWdsSessionStart:
            if (s->bound!=c.subscription || !s->profile || s->profile==255 || s->connection!=1 ||
                s->handle || s->started || s->uncertain) return 0;
            s->message=QmWdsStart; add(0x19,c.ip_family);add(0x30,c.technology_preference);
            add(0x31,s->profile);add(0x35,c.call_type);break;
        case QmWdsSessionRead:
            s->message=QmWdsSettings;n=cbd_tlv_u32(t,21,0x10,0xa310);break;
        case QmWdsSessionStop:
            if (!s->handle || s->stop_attempted || s->uncertain) return 0;
            s->message=QmWdsStop;n=cbd_tlv_u32(t,21,1,s->handle);break;
        default:return 0;
    }
    return cbd_request(p,++s->transaction,s->message,n);
}
static inline void qm_wds_session_sent(QmWdsSession *s,uint64_t epoch,unsigned admitted,int rc,uint32_t now) {
    if (s->epoch!=epoch || !admitted) { qm_wds_session_peer_lost(s);return; }
    if (s->message==QmWdsStop) s->stop_attempted=true;
    if (rc) { mwds_fail(s,rc);return; }
    s->pending=true;++s->requests;s->deadline=now+(s->message==QmWdsStart?60000:5000);
}
// MPSS can tear a bearer down during carrier activation before the owner
// issues STOP. NO_EFFECT alone is not a release acknowledgement. Keep the
// handle and ask the original bound client once, before the xigua close pass.
template<class Send>
static inline bool mwds_verify_stop(QmWdsSession &s,uint64_t epoch,bool admitted,uint32_t now,Send send) {
    if (s.phase!=QmWdsSessionVerifyStop || s.pending || s.failed || s.uncertain ||
        !s.stop_attempted || !s.handle || s.message!=QmWdsStop || s.last_reply.error!=26) return false;
    if (!admitted || s.epoch!=epoch || s.transaction==UINT16_MAX) {
        qm_wds_session_peer_lost(&s);return false;
    }
    uint8_t p[7];
    s.message=QmWdsStatus;
    const auto n=cbd_request(p,++s.transaction,s.message,0);
    qm_wds_session_sent(&s,epoch,1,send(p,n),now);
    return s.pending;
}
static inline int qm_wds_session_receive(QmWdsSession *s,uint64_t epoch,unsigned admitted,
        unsigned local,unsigned node,unsigned port,const uint8_t *p,unsigned n,uint32_t now) {
    if (!s || !s->pending || s->epoch!=epoch || !admitted || s->local!=local ||
        s->node!=node || s->port!=port || !p || n<7 || p[0]!=2 ||
        cbd_rd16(p+1)!=s->transaction || cbd_rd16(p+3)!=s->message) return QmUnrelated;
    if (int32_t(now-s->deadline)>=0) return mwds_fail(s,ETIMEDOUT);
    if (!mwds_unique(p,n)) return mwds_fail(s,QmMalformed);
    const auto *result=mwds_field(p,n,2,4);
    if (!result || cbd_rd16(result)>1 || !!cbd_rd16(result)!=!!cbd_rd16(result+2))
        return mwds_fail(s,QmMalformed);
    s->last_reply={};++s->replies;
    auto &r=s->last_reply;
    if ((r.error=cbd_rd16(result+2))) {
        if (s->phase==QmWdsSessionStop && s->message==QmWdsStop && r.error==26 &&
            n==14 && s->stop_attempted && s->handle && !s->failed && !s->uncertain) {
            s->pending=false;s->phase=QmWdsSessionVerifyStop;return 0;
        }
        if (s->message==QmWdsStart) {
            if (const auto *d=mwds_field(p,n,0x10,2)) r.call_end=cbd_rd16(d);
            if (const auto *d=mwds_field(p,n,0x11,4)) {
                r.verbose_type=cbd_rd16(d);r.verbose_reason=(int16_t)cbd_rd16(d+2);
            }
            if (mwds_field(p,n,1,4)) return mwds_fail(s,QmMalformed);
        }
        s->pending=false;return mwds_fail(s,QmRemoteError);
    }
    const auto *one=mwds_field(p,n,1,1);
    switch (s->phase) {
        case QmWdsSessionMux:case QmWdsSessionBind:break;
        case QmWdsSessionFamily:
            if (s->config.profile_index) {
                s->profile=s->config.profile_index;
                s->phase=QmWdsSessionProfile; // Next is Check. Never query a default profile for IMS.
            }
            break;
        case QmWdsSessionGet: {
            const auto *d=mwds_field(p,n,0x10,4);
            if (!d || (s->bound=cbd_rd32(d))!=s->config.subscription) return mwds_fail(s,EINVAL);
            break;
        }
        case QmWdsSessionProfile:
            if (!one || !*one || *one==255) return mwds_fail(s,EINVAL);
            s->profile=*one;break;
        case QmWdsSessionCheck:case QmWdsSessionConnected:
            if (!one || *one<1 || *one>4) return mwds_fail(s,QmMalformed);
            s->connection=*one;
            if (*one!=(s->phase==QmWdsSessionCheck?1:2)) return mwds_fail(s,ENETDOWN);
            break;
        case QmWdsSessionStart: {
            const auto *d=mwds_field(p,n,1,4);
            if (!d || !cbd_rd32(d) || cbd_rd32(d)==UINT32_MAX) return mwds_fail(s,QmMalformed);
            s->handle=cbd_rd32(d);s->started=true;break;
        }
        case QmWdsSessionRead:
            if (!s->handle || s->connection!=2 || !(s->config.mux_id!=1 ?
                mwds_ims_settings(p,n,s->config.ip_family,&s->settings) : mwds_settings(p,n,&s->settings)))
                return mwds_fail(s,EINVAL);
            s->ready=true;break;
        case QmWdsSessionVerifyStop:
            if (!one || *one!=1 || s->message!=QmWdsStatus || !s->stop_attempted || !s->handle) {
                s->uncertain=true;return mwds_fail(s,one?EBUSY:QmMalformed);
            }
            s->connection=1;s->phase=QmWdsSessionStop;
            [[fallthrough]];
        case QmWdsSessionStop:
            s->handle=0;s->stopped=true;s->ready=false;s->started=false;break;
        default:return mwds_fail(s,EINVAL);
    }
    s->pending=false;++s->phase;return 0;
}
