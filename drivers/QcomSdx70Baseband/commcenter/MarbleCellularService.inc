// SPDX-License-Identifier: BSD-2-Clause-Patent
// Same lifetime as the board MPSS worker. The network report is diagnostic
// only.
#include <sys/sysctl.h>
#include "MarbleCellularService.h"
extern "C" {
volatile int32_t native_xigua_service[28];
volatile int32_t native_xigua_ct[8];
volatile int32_t native_xigua_bbfw[8];
extern volatile uint64_t marble_system_sleep[24];
}
static IOLock *marbleCellLock;
static MarbleCellConfig marblePublished;
static bool marbleBbfwLogged;
static int readMarbleCell SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    if (req->newptr || !marbleCellLock) return EINVAL;
    IOLockLock(marbleCellLock);
    MarbleCellConfig data=marblePublished;
    IOLockUnlock(marbleCellLock);
    data.version=MARBLE_NET_VERSION;
    data.rx=native_xigua_wan[14];data.tx=native_xigua_wan[16];
    data.rat=uint32_t(native_radio_status[2][7]);
    data.wake=uint32_t(marble_system_sleep[2]);
    data.checks=uint32_t(native_xigua_wds[24]);
    return SYSCTL_OUT(req,&data,sizeof data);
}
static int reportMarbleCell SYSCTL_HANDLER_ARGS {
    if (!kauth_cred_issuser(kauth_cred_get())) return EPERM;
    static_assert(sizeof(MarbleCellReport)==MARBLE_NET_REPORT_TOTAL_WORDS*sizeof(int32_t));
    constexpr size_t kBaseBytes=MARBLE_NET_REPORT_BASE_WORDS*sizeof(int32_t);
    if (!req->newptr || req->oldptr || (req->newlen!=kBaseBytes && req->newlen!=sizeof(MarbleCellReport)))
        return EINVAL;
    int32_t words[MARBLE_NET_REPORT_TOTAL_WORDS]={};
    int rc=SYSCTL_IN(req,words,req->newlen);
    if (rc || words[0]!=MARBLE_NET_VERSION) return rc?rc:EINVAL;
    bool logBbfw=false;
    IOLockLock(marbleCellLock);
    for (unsigned i=0;i<24;++i) native_xigua_service[4+i]=words[i];
    for (unsigned i=0;i<8;++i) native_xigua_ct[i]=words[24+i];
    if (req->newlen==sizeof(MarbleCellReport) && words[32]) {
        bool changed=!marbleBbfwLogged;
        for (unsigned i=0;i<MARBLE_NET_REPORT_BBFW_WORDS;++i) {
            if (native_xigua_bbfw[i]!=words[32+i]) changed=true;
            native_xigua_bbfw[i]=words[32+i];
        }
        if (changed) { marbleBbfwLogged=true; logBbfw=true; }
    }
    native_xigua_service[3]=native_xigua_service[3]+1;
    IOLockUnlock(marbleCellLock);
    if (logBbfw) {
        printf("XIGUA preboot bbfw: rc=%d total=%d present=%d extracted=%d ticket=%d chosen=%d active_written=%d\n",
               words[33],words[34],words[35],words[36],words[37],words[38],words[39]);
    }
    return 0;
}
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_cellular,
    CTLTYPE_OPAQUE|CTLFLAG_RD|CTLFLAG_LOCKED,0,0,readMarbleCell,"S,MarbleCellConfig","Active pdp_ip0 settings");
SYSCTL_OID_MANUAL(_kern,OID_AUTO,marble_cellular_report,
    CTLTYPE_OPAQUE|CTLFLAG_WR|CTLFLAG_LOCKED,0,0,reportMarbleCell,"S,MarbleCellReport","Local network test counters");
static void startMarbleCell() {
    if (marbleCellLock) return;
    marbleCellLock=IOLockAlloc();
    if (!marbleCellLock) { native_xigua_service[0]=-ENOMEM;return; }
    sysctl_register_oid(&sysctl__kern_marble_cellular);
    sysctl_register_oid(&sysctl__kern_marble_cellular_report);
    native_xigua_service[0]=1;
}
extern "C" void marble_cell_config_set(const MarbleCellConfig *value) {
    if (!marbleCellLock) return;
    IOLockLock(marbleCellLock);
    const uint32_t next=marblePublished.generation+1;
    marblePublished=value?*value:MarbleCellConfig{};
    marblePublished.generation=next;
    native_xigua_service[1]=marblePublished.active;
    native_xigua_service[2]=next;
    IOLockUnlock(marbleCellLock);
}
