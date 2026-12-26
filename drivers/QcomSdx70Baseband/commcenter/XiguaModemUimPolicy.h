/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_MODEM_UIM_POLICY_H
#define XIGUA_MODEM_UIM_POLICY_H
#include "QcomModem.h"

/* The NAS/WDS owner binds secondary subscription 1 on physical slot 1.
 * Resolve the provisioned application index rather than assuming a CSIM is
 * present before the USIM. A USIM-only card has secondary GW=0x0100 and no
 * secondary 1x session. Never select or change a provisioning session here. */
static inline int xigua_modem_uim_secondary_ready(const QmStatus *u) {
    if(!u || u->cards!=2 || u->card_state[1]!=1 ||
       u->provisioning_index[0]!=0xffff || u->provisioning_index[1]!=0xffff ||
       !u->application_count[1] || u->application_count[1]>8)return 0;
    unsigned gw=u->provisioning_index[2], app=gw&0xff;
    if((gw>>8)!=1 || app>=u->application_count[1] ||
       u->application_type[1][app]!=2 || u->application_state[1][app]!=7)return 0;
    unsigned cdma=u->provisioning_index[3];
    if(cdma==0xffff)return 1;
    app=cdma&0xff;
    return (cdma>>8)==1 && app<u->application_count[1] &&
        u->application_type[1][app]==4 && u->application_state[1][app]==7;
}

/* Dual-SIM / hotplug readiness: admit 0, 1 (slot 0 or slot 1), or 2 SIMs.
 * Wait briefly for any present card's GW provisioning app to reach READY (7),
 * then publish regardless (e.g. 0 SIMs or PIN-locked SIM) after bounded polls. */
#ifndef XIGUA_MODEM_UIM_ANY_READY
#define XIGUA_MODEM_UIM_ANY_READY 1
static inline int xigua_modem_uim_any_ready(const QmStatus *u, unsigned sample) {
    if(!u || !u->cards || u->cards>5)return 0;
    unsigned present=0, ready=0;
    const unsigned slots=u->cards<2?u->cards:2;
    for(unsigned s=0;s<slots;++s){
        if(u->card_state[s]!=1)continue;
        ++present;
        if(!u->application_count[s]||u->application_count[s]>8)continue;
        unsigned gw=u->provisioning_index[s==0?0:2], app=gw&0xff;
        if((gw>>8)==s && app<u->application_count[s] &&
           u->application_state[s][app]==7)++ready;
    }
    if(present)return ready==present || sample>=6;
    return sample>=2;
}
#endif
#endif
