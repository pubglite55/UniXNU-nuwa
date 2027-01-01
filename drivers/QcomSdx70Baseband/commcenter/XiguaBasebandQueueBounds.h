/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef XIGUA_BASEBAND_QUEUE_BOUNDS_H
#define XIGUA_BASEBAND_QUEUE_BOUNDS_H
#include <stdint.h>
enum {XBB_TX_LIMIT=128, XBB_TX_BYTES=256*1024, XBB_TX_FRAME_MAX=17376,
      XBB_TX_CONTROL_SLOTS=4, XBB_TX_CONTROL_BYTES=8192,
      XBB_MODEM_CLIENT_GRANTS=192};
enum XbbTxAdmission {XbbTxAccept,XbbTxInvalid,XbbTxFull,XbbTxBytes};
static inline enum XbbTxAdmission xbb_tx_admit(unsigned count,uint32_t bytes,uint32_t len,int control){
    const unsigned limit = XBB_TX_LIMIT - (control ? 0u : (unsigned)XBB_TX_CONTROL_SLOTS);
    const uint32_t budget = XBB_TX_BYTES - (control ? 0u : (uint32_t)XBB_TX_CONTROL_BYTES);
    if(!len||len>XBB_TX_FRAME_MAX||count>XBB_TX_LIMIT||bytes>XBB_TX_BYTES)return XbbTxInvalid;
    if(count>=limit)return XbbTxFull;
    if(bytes>=budget||len>budget-bytes)return XbbTxBytes;
    return XbbTxAccept;
}
#endif
