// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wire adapter for the xigua readback hooks. Included by coachz_bb_data.h
// after its DPM/WDA encoders. No data path is admitted by this header.
#pragma once
#include <stddef.h>
#include <stdint.h>
enum { QmWdaService=26, QmWdaSet=0x20, QmWdaGet=0x21 };
typedef struct {
    uint32_t type, interface_number, producer, consumer, rx_bytes;
} QmDataPortConfig;
typedef struct {
    uint32_t error, present, qos, link, ul, dl, dl_count, dl_bytes, ul_count, ul_bytes;
} QmDataFormat;
static inline int marble_data_config_ok(const QmDataPortConfig *cfg) {
    return cfg && cfg->type==CBD_EP_EMBEDDED && cfg->interface_number==CBD_EP_INTERFACE &&
        cfg->producer==CBD_IPA_AP_MODEM_TX && cfg->consumer==CBD_IPA_AP_MODEM_RX &&
        cfg->rx_bytes==CBD_DL_MAX_SIZE;
}
static inline size_t qm_dpm_open_request(const QmDataPortConfig *cfg,uint16_t txn,
                                          uint8_t *sdu,uint32_t room) {
    if (!sdu || !txn || !marble_data_config_ok(cfg)) return 0;
    return cbd_dpm_open(sdu,room,txn);
}
static inline size_t qm_wda_format_request(const QmDataPortConfig *cfg,unsigned op,
                                           uint16_t txn,uint8_t *sdu,uint32_t room) {
    if (!sdu || !txn || !marble_data_config_ok(cfg)) return 0;
    if (op==QmWdaSet) return cbd_wda_set(sdu,room,txn,QCOM_BASEBAND_DAP_FIRST);
    if (op!=QmWdaGet || room<18) return 0;
    return cbd_request(sdu,txn,QmWdaGet,cbd_tlv_endpoint(sdu+7,room-7,0x10));
}
static inline int qm_data_port_response(unsigned svc,unsigned op,uint16_t txn,
                                        const uint8_t *p,uint32_t n,QmDataFormat *v) {
    if (svc!=QmWdaService || op!=QmWdaGet || !txn || !p || !v || n<7 || p[0]!=2 ||
        cbd_rd16(p+1)!=txn || cbd_rd16(p+3)!=op || cbd_rd16(p+5)!=n-7) return -1;
    __builtin_memset(v,0,sizeof *v);
    unsigned result=0;
    uint8_t seen[32]={0};
    for (unsigned i=7;i<n;) {
        if (n-i<3) return -1;
        unsigned t=p[i],z=cbd_rd16(p+i+1); i+=3;
        if (z>n-i || (seen[t/8]&(1u<<(t%8)))) return -1;
        seen[t/8]|=(uint8_t)(1u<<(t%8));
        const uint8_t *d=p+i; i+=z;
        if (t==2) {
            if (z!=4 || cbd_rd16(d)>1) return -1;
            v->error=cbd_rd16(d+2);
            if (!!cbd_rd16(d)!=!!v->error) return -1;
            result=1; continue;
        }
        if (t<0x10 || t>0x18 || t==0x14) continue;
        if (z!=(t==0x10 ? 1u:4u)) return -1;
        v->present|=1u<<(t-0x10);
        unsigned a=z==1?d[0]:cbd_rd32(d);
        switch(t) {
            case 0x10:v->qos=a;break;
            case 0x11:v->link=a;break;
            case 0x12:v->ul=a;break;
            case 0x13:v->dl=a;break;
            case 0x15:v->dl_count=a;break;
            case 0x16:v->dl_bytes=a;break;
            case 0x17:v->ul_count=a;break;
            case 0x18:v->ul_bytes=a;break;
        }
    }
    return result ? (v->error?1:0) : -1;
}
static inline int qm_wda_qmap_protocol_verified(const QmDataFormat *v) {
    return v && !v->error && (v->present&14)==14 && !v->qos &&
        v->link==CBD_LLP_RAW_IP && v->ul==CBD_DAP_QMAP && v->dl==CBD_DAP_QMAP;
}
/* Embedded-IPA Qualcomm modems (SDX70/SM7475) legitimately report dl_bytes = 63 on
 * single-datagram QMAP; match QcomIpaWan.h mwReady() by accepting dl_bytes in [1..2048]
 * while requiring ul_bytes >= QCOM_BASEBAND_PDP_MTU + 4 (1504..2048). */
static inline int marble_wda_rx_limits(const QmDataFormat *v) {
    return qm_wda_qmap_protocol_verified(v) && (v->present&0x1e0)==0x1e0 &&
        v->dl_count==1 && v->dl_bytes>=1 && v->dl_bytes<=2048 &&
        v->ul_count==1 && v->ul_bytes>=QCOM_BASEBAND_PDP_MTU+4 && v->ul_bytes<=2048;
}
