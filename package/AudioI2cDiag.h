/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef AUDIO_I2C_DIAG_H
#define AUDIO_I2C_DIAG_H
#include "GeniI2c.h"

/* Last failed transfer, not a live MMIO view. [0] valid:31, failure path:24..27
 * (1=start, 2=poll, 3=timeout), phase:20..23, bus:16..19, address:8..15, error:0..7.
 * [1] error_status (latched before IRQ clear), [2] timeouts, [3] stray,
 * [4..6] current TX/RX FIFO status / M_IRQ_STATUS (can already be cleared),
 * [7] TX FIFO depth | RX FIFO depth << 16; [8..15] ctl/io pairs for GPIO 0/1/182/183.
 * Missing pin mappings read as UINT32_MAX. Snapshot reads status only, never FIFO data.
 */
static inline void audio_i2c_snapshot(const GeniI2c *g, unsigned bus, unsigned path,
                                     const uintptr_t pins[4], uint32_t (*pin_read)(uintptr_t, uint32_t),
                                     uint32_t out[16]) {
    out[0] = 0x80000000u | ((path & 15u) << 24) | ((uint32_t)(g->phase & 15u) << 20) |
        ((bus & 15u) << 16) | ((uint32_t)g->address << 8) | g->error;
    out[1] = g->error_status; out[2] = g->timeouts; out[3] = g->stray;
    out[4] = g->io.read(g->io.ctx, GENI_TX_FIFO_STATUS);
    out[5] = g->io.read(g->io.ctx, GENI_RX_FIFO_STATUS);
    out[6] = g->io.read(g->io.ctx, GENI_M_IRQ_STATUS);
    out[7] = (g->tx_fifo_words & 0xffffu) | ((g->rx_fifo_words & 0xffffu) << 16);
    for (unsigned i = 0; i < 4; ++i) {
        out[8 + 2 * i] = pins[i] ? pin_read(pins[i], 0) : UINT32_MAX;
        out[9 + 2 * i] = pins[i] ? pin_read(pins[i], 4) : UINT32_MAX;
    }
}
#endif
