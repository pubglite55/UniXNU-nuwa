// SPDX-License-Identifier: BSD-2-Clause-Patent
// NAS observation on a dedicated port. Stage 26 also runs a bounded,
// power-cycle-only LTE comparison before radio online. From stage 28 this
// runs after a confirmed DMS Online. No DDS or NV writes.
constexpr uint32_t kNasPort=0x4210;
struct MarbleNas {
    uint64_t epoch;
    uint32_t node,port,next,deadline;
    uint16_t txn,waiting,mcc,mnc;
    uint8_t pcs,phase,retries;
    bool subscribed,havePlmn;
};
MarbleNas nas;
static XiguaNasImsPrefState mtVops;
static void nasRetire() {
    if (nas.port && nas.node==gRemoteNode) basebandQrtrDelClient(kNasPort);
    const uint16_t txn=nas.txn;
    nas={}; nas.txn=txn;
    native_xigua_nas[3]=0;mtVops={};
    for (unsigned i=30;i<=35;++i) native_xigua_voice[i]=0;
}
static void nasObserve(const uint8_t *p,unsigned n) {
    auto *v=native_xigua_nas;
    const unsigned msg=xigua_nas_u16(p+3);
    const bool ind=p[0]==4;
    if (msg==0x4d || msg==0x4e) {
        if (native_xigua_voice[0]) {
            if (!ind) mtVops={};
            xigua_nas_ims_pref_observe_sysinfo(&mtVops,p,n);
            auto *q=native_xigua_voice;
            q[30]=mtVops.valid;q[31]=mtVops.lte_service;q[32]=mtVops.lte_vops;
            q[33]=mtVops.nr_service;q[34]=mtVops.nr_vops;q[35]=mtVops.radio_if;
        }
        nas.havePlmn=xigua_nas_extract_plmn(p,n,&nas.mcc,&nas.mnc,&nas.pcs);
        v[9]=nas.havePlmn;
        v[7]=-1; v[8]=-1;
    }
    for (unsigned at=7;at<n;) {
        if (n-at<3) break;
        unsigned t=p[at],z=xigua_nas_u16(p+at+1);at+=3;
        if (z>n-at) break;
        if ((msg==0x4d || msg==0x4e) && z==3) {
            if (t==0x14) v[7]=p[at];
            if (t==(ind?0x4cu:0x4au)) v[8]=p[at];
        }
        if ((msg==0x4f || msg==0x51) && xigua_nas_signal_field_valid(t,p+at,z))
            v[t==0x14?10:11]=(int16_t)xigua_nas_u16(p+at+(t==0x14?2:0));
        at+=z;
    }
}
static void nasReply(unsigned node,unsigned port,const uint8_t *p,unsigned n) {
    if (!nas.port || node!=nas.node || port!=nas.port || nas.epoch!=xiguaEpoch ||
        !xiguaAdmitted || n<7 || !native_xigua_uim[3]) return;
    auto *v=native_xigua_nas;
    if (p[0]==4) {
        if (xigua_nas_control_indication_valid(p,n)) { v[12]=v[12]+1; nasObserve(p,n); }
        return;
    }
    if (!nas.waiting || (int32_t)(mft_ms()-nas.deadline)>=0) return;
    const unsigned msg=nas.waiting;
    const int rc=marble_nas_result(p,n,nas.txn,msg);
    if (rc==-2) return;
    nas.waiting=0; v[2]=v[2]+1;
    if (msg==0x33 || msg==0x34) {
        auto *pref=native_xigua_pref;
        if (msg==0x33) {
            pref[4]=rc;pref[1]=rc?-1:3;
        } else {
            const int value=(int)marble_nas_pref(p,n,nas.txn);
            if (pref[1]==1) {
                pref[2]=rc;pref[3]=value;
                pref[1]=(value&0x10)?(value==0x10?3:2):-1;
            } else {
                pref[5]=value;pref[6]=!rc && value==0x10;pref[1]=pref[6]?4:-1;
            }
        }
        if (pref[6] && native_xigua_lte[0]) {
            native_xigua_lte[2]=native_radio_status[2][1];
            native_xigua_lte[3]=mft_ms();
            nas.phase=1;
        }
        nas.next=mft_ms()+100;return;
    }
    if (msg==3) {
        v[4]=rc;
        nas.subscribed=!rc; v[3]=nas.subscribed;
        if (rc && !nas.retries++) { nas.phase=0;nas.next=mft_ms()+100;return; }
    } else if (msg==0x4d || msg==0x4f) {
        v[msg==0x4d?5:6]=rc;
        if (!rc) nasObserve(p,n);
    } else if (msg==0x44) {
        uint8_t names[512];XiguaNasPlmnNameParts parts={};
        v[13]=rc;v[14]=!rc && xigua_nas_build_opname_ind_from_plmn_resp(p,n,names,sizeof names,&parts);
    }
    nas.next=mft_ms()+40;
    if (nas.phase==3 && !nas.havePlmn) nas.phase=4;
    if (nas.phase>=4) { nas.phase=1;nas.next=mft_ms()+15000; }
}
static void nasPoll() {
    auto *v=native_xigua_nas;
    if (!v[0]) return;
    const auto &peer=radioPeers[2]; const uint32_t now=mft_ms();
    const XiguaNasControlOwner owner={xiguaEpoch,2592000000u,(unsigned)xiguaAdmitted,
        (unsigned)native_xigua_uim[3],(unsigned)(native_xigua_uim[5]==1 && native_xigua_uim[6]==2)};
    if (!xigua_nas_control_ready(owner,now) || !peer.port ||
        (nas.port && (peer.node!=nas.node || peer.port!=nas.port || nas.epoch!=xiguaEpoch))) {
        if (nas.port) nasRetire();
        return;
    }
    if (!nas.port) {
        nas.port=peer.port;nas.node=peer.node;nas.epoch=xiguaEpoch;
        if (!nas.txn) nas.txn=0x7800;
    }
    if (nas.waiting) {
        if ((int32_t)(now-nas.deadline)<0) return;
        v[15]=v[15]+1;
        if (nas.waiting==0x33 || nas.waiting==0x34) {
            native_xigua_pref[1]=-1;native_xigua_pref[7]=ETIMEDOUT;
        }
        if (nas.waiting==3 && !nas.retries++) nas.phase=0;
        else nas.phase=1;
        nas.waiting=0;nas.next=now+5000;return;
    }
    if (gTxCount || (int32_t)(now-nas.next)<0 || nas.txn==UINT16_MAX) return;
    uint8_t req[32]={}; unsigned n=7; ++nas.txn;
    auto *pref=native_xigua_pref;
    const auto *d=native_radio_status[0];
    const bool online=d[1] && !d[2] && d[3]==0 && native_radio_online[1] && !native_radio_online[2];
    native_xigua_lte[1]=online;
    if (nas.subscribed && pref[0] && (!native_xigua_lte[0] || online) && pref[1]>=0 && pref[1]<4) {
        if (!pref[1]) pref[1]=1;
        if (pref[1]==2) n=marble_nas_lte(nas.txn,(uint16_t)pref[3],req,sizeof req);
        else {wr16(req+1,nas.txn);req[3]=0x34;}
        if (!n || qrtrEmit(QCOM_QRTR_DATA,kNasPort,nas.node,nas.port,req,n)) {
            pref[1]=-1;pref[7]=EIO;return;
        }
        nas.waiting=req[3];nas.deadline=now+5000;v[1]=v[1]+1;
        return;
    }
    if (nas.phase==0) n=marble_nas_subscribe(nas.txn,nas.retries!=0,req,sizeof req);
    else if (nas.phase==3 && nas.havePlmn)
        n=xigua_nas_build_plmn_name_req(nas.txn,nas.mcc,nas.mnc,nas.pcs,req,sizeof req);
    else {
        if (nas.phase>=3) nas.phase=1;
        wr16(req+1,nas.txn);req[3]=nas.phase==1?0x4d:0x4f;
    }
    if (!n || qrtrEmit(QCOM_QRTR_DATA,kNasPort,nas.node,nas.port,req,n)) { nas.next=now+5000;return; }
    ++nas.phase;nas.waiting=req[3];nas.deadline=now+3000;v[1]=v[1]+1;
}
