/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "AudioI2cDiag.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct Fake {uint32_t irq, tx, rx, reads, writes;};
static uint32_t read_reg(void *ctx, uint32_t reg) {
    struct Fake *f = ctx;
    ++f->reads;
    switch (reg) {
    case GENI_M_IRQ_STATUS: return f->irq;
    case GENI_TX_FIFO_STATUS: return f->tx;
    case GENI_RX_FIFO_STATUS: return f->rx;
    default: assert(0 && "snapshot must not consume FIFO data"); return 0;
    }
}
static void write_reg(void *ctx, uint32_t reg, uint32_t value) {
    struct Fake *f = ctx;
    ++f->writes;
    if (reg == GENI_M_IRQ_CLEAR) f->irq &= ~value;
}
static uint32_t read_pin(uintptr_t pin, uint32_t reg) {
    assert(reg == 0 || reg == 4);
    return (uint32_t)pin + reg;
}
static void snapshot(GeniI2c *g, unsigned path) {
    struct Fake *f = g->io.ctx;
    const uintptr_t pins[4] = {0x100, 0x200, 0x300, 0};
    struct {uint32_t before, d[16], after;} out;
    memset(&out, 0xa5, sizeof out);
    const unsigned writes = f->writes, reads = f->reads;
    audio_i2c_snapshot(g, 1, path, pins, read_pin, out.d);
    assert(out.before == 0xa5a5a5a5u && out.after == 0xa5a5a5a5u);
    assert(out.d[0] == (0x80000000u | path << 24 | (uint32_t)g->phase << 20 | 1u << 16 | 0x42u << 8 | g->error));
    assert(out.d[1] == g->error_status && out.d[2] == g->timeouts && out.d[3] == g->stray);
    assert(out.d[4] == f->tx && out.d[5] == f->rx && out.d[6] == f->irq);
    assert(out.d[7] == (16u | 32u << 16));
    for (unsigned i = 0; i < 3; ++i) {
        assert(out.d[8 + i * 2] == pins[i] && out.d[9 + i * 2] == pins[i] + 4);
    }
    assert(out.d[14] == UINT32_MAX && out.d[15] == UINT32_MAX);
    assert(f->writes == writes && f->reads == reads + 3);
}
int main(void) {
    struct Fake f = {0, 7, 9, 0, 0};
    GeniI2c g = {0};
    g.io = (GeniIo){read_reg, write_reg, &f};
    g.address = 0x42; g.tx_fifo_words = 16; g.rx_fifo_words = 32; g.stray = 5;
    /* Real poll clears IRQ first; error_status must preserve the NACK/bus bits. */
    const uint32_t errors[] = {1u << 9, 1u << 10, GENI_M_ILLEGAL_CMD};
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; ++i) {
        g.phase = GeniWriteDone; f.irq = errors[i] | GENI_M_CMD_DONE;
        assert(geni_i2c_poll(&g) == GeniFailed);
        assert(g.error == GeniErrBus && g.error_status == (errors[i] | GENI_M_CMD_DONE) && f.irq == 0);
        snapshot(&g, 2);
    }
    g.phase = GeniWriteDone; f.irq = 0;
    assert(geni_i2c_timeout(&g) == GeniPending && g.phase == GeniCancelling);
    assert(geni_i2c_timeout(&g) == GeniPending && g.phase == GeniAborting);
    assert(geni_i2c_timeout(&g) == GeniFailed && g.error == GeniErrTimeout && g.timeouts == 1);
    snapshot(&g, 3);
    /* Busy-start refusal preserves the phase, and is labeled as a start failure. */
    g.phase = GeniWriteDone;
    const uint8_t cmd[] = {0, 0, 0, 0};
    assert(geni_i2c_start_read_bytes(&g, cmd, sizeof cmd, 4) != 0);
    snapshot(&g, 1);
    puts("Audio I2C diag: bus/NACK/timeout/start failure, 16-word bounds, GPIO order, read-only snapshot PASS");
    return 0;
}
