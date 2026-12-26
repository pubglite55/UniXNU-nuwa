// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>
enum { XiguaBasebandTxBatch=8 };
struct XiguaBasebandTxPacket { const uint8_t *ip; uint32_t bytes; };
extern "C" {
void xigua_baseband_tx_kick(void);
unsigned xigua_baseband_tx_capacity(void);
int xigua_baseband_tx_batch(uint32_t,const XiguaBasebandTxPacket *,unsigned);
void xigua_baseband_tx_poll(void);
}
