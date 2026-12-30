/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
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
    const unsigned phase = g->failure_valid && path != 1 ? g->failure_phase : g->phase;
    out[0] = 0x80000000u | ((path & 15u) << 24) | ((uint32_t)(phase & 15u) << 20) |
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

/* Extended per-amplifier failure: the legacy 16 words followed by raw GP_LENGTH,
 * IOS, amplifier index, big-endian register bytes, TX/RX lengths (low/high 16),
 * M_CMD0, M_CLK_CFG and SCL_COUNTERS. Never infer address ACK from IRQ bit10 alone. */
static inline void audio_i2c_snapshot_ext(const GeniI2c *g, unsigned bus, unsigned path,
                                         const uintptr_t pins[4], uint32_t (*pin_read)(uintptr_t, uint32_t),
                                         unsigned amp, const uint8_t *bytes, unsigned length,
                                         unsigned read_length, uint32_t out[24]) {
    audio_i2c_snapshot(g, bus, path, pins, pin_read, out);
    out[16] = g->failure_valid && path != 1 ? g->failure_gp_length : g->io.read(g->io.ctx, GENI_M_GP_LENGTH);
    out[17] = g->failure_valid && path != 1 ? g->failure_ios : g->io.read(g->io.ctx, GENI_IOS);
    out[18] = amp;
    out[19] = 0;
    for (unsigned i = 0; bytes && i < length && i < 4; ++i) out[19] = (out[19] << 8) | bytes[i];
    out[20] = (length & 0xffffu) | ((read_length & 0xffffu) << 16);
    out[21] = g->io.read(g->io.ctx, GENI_M_CMD0);
    out[22] = g->io.read(g->io.ctx, GENI_CLK_CFG);
    out[23] = g->io.read(g->io.ctx, GENI_SCL_COUNTERS);
}

/* Explicit pointers retain volatile on the stored words without volatile array
 * parameters, which Apple Clang diagnoses under the kernel's gnu++2b -Werror. */
static inline int audio_i2c_publish(const uint32_t words[24], unsigned amp, unsigned count,
                                    volatile uint32_t *last, volatile uint32_t (*per_amp)[24]) {
    if (amp >= count) return 0;
    per_amp[amp][0] = 0;
    last[0] = 0;
    for (unsigned i = 1; i < 24; ++i) per_amp[amp][i] = words[i];
    for (unsigned i = 1; i < 16; ++i) last[i] = words[i];
    __atomic_store_n(&per_amp[amp][0], words[0], __ATOMIC_RELEASE);
    __atomic_store_n(&last[0], words[0], __ATOMIC_RELEASE);
    return 1;
}
#endif
