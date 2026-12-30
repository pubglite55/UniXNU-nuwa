/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#include "AudioI2cDiag.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct Fake {
    uint32_t r[0x1000 / 4], reads, writes, fifo_reads, fifo_writes;
    int poison_clear, poison_cancel;
};
static uint32_t read_reg(void *ctx, uint32_t reg) {
    struct Fake *f = ctx;
    assert(reg < sizeof f->r && !(reg & 3));
    ++f->reads;
    if (reg == GENI_RX_FIFO) ++f->fifo_reads;
    return f->r[reg / 4];
}
static void write_reg(void *ctx, uint32_t reg, uint32_t value) {
    struct Fake *f = ctx;
    assert(reg < sizeof f->r && !(reg & 3));
    ++f->writes;
    f->r[reg / 4] = value;
    if (reg == GENI_TX_FIFO) ++f->fifo_writes;
    if (reg == GENI_M_IRQ_CLEAR) {
        f->r[GENI_M_IRQ_STATUS / 4] &= ~value;
        if (f->poison_clear) {
            f->r[GENI_M_GP_LENGTH / 4] = 0xdead;
            f->r[GENI_IOS / 4] = 0xbeef;
        }
    }
    if (reg == GENI_M_CMD_CTRL && f->poison_cancel) {
        f->r[GENI_M_GP_LENGTH / 4] = 0xbad;
        f->r[GENI_IOS / 4] = 0xf00d;
    }
}
static uint32_t read_pin(uintptr_t pin, uint32_t reg) {
    assert(reg == 0 || reg == 4);
    return (uint32_t)pin + reg;
}
static void snapshot(GeniI2c *g, unsigned path, unsigned amp, uint32_t result[24]) {
    struct Fake *f = g->io.ctx;
    const uintptr_t pins[4] = {0x100, 0x200, 0x300, 0};
    const uint8_t bytes[] = {0x12, 0x34, 0x56, 0x78};
    struct {uint32_t before, d[24], after;} out;
    memset(&out, 0xa5, sizeof out);
    const unsigned writes = f->writes, fifo = f->fifo_reads;
    audio_i2c_snapshot_ext(g, 1, path, pins, read_pin, amp, bytes, 4, 4, out.d);
    assert(out.before == 0xa5a5a5a5u && out.after == 0xa5a5a5a5u);
    unsigned phase = g->failure_valid && path != 1 ? g->failure_phase : g->phase;
    assert(out.d[0] == (0x80000000u | path << 24 | phase << 20 | 1u << 16 | (uint32_t)g->address << 8 | g->error));
    assert(out.d[1] == g->error_status && out.d[2] == g->timeouts && out.d[3] == g->stray);
    assert(out.d[4] == f->r[GENI_TX_FIFO_STATUS / 4] && out.d[5] == f->r[GENI_RX_FIFO_STATUS / 4]);
    assert(out.d[6] == f->r[GENI_M_IRQ_STATUS / 4]);
    assert(out.d[7] == (16u | 32u << 16));
    for (unsigned i = 0; i < 3; ++i) {
        assert(out.d[8 + i * 2] == pins[i] && out.d[9 + i * 2] == pins[i] + 4);
    }
    assert(out.d[14] == UINT32_MAX && out.d[15] == UINT32_MAX);
    assert(out.d[18] == amp && out.d[19] == 0x12345678 && out.d[20] == 0x40004);
    assert(out.d[21] == f->r[GENI_M_CMD0 / 4]);
    assert(out.d[22] == f->r[GENI_CLK_CFG / 4] && out.d[23] == f->r[GENI_SCL_COUNTERS / 4]);
    assert(f->writes == writes && f->fifo_reads == fifo);
    memcpy(result, out.d, sizeof out.d);
}
int main(void) {
    struct Fake f = {0};
    GeniI2c g = {0};
    g.io = (GeniIo){read_reg, write_reg, &f};
    g.address = 0x40; g.tx_fifo_words = 16; g.rx_fifo_words = 32; g.stray = 5;
    f.r[GENI_CLK_CFG / 4] = 0x21;
    f.r[GENI_SCL_COUNTERS / 4] = 5u << 20 | 11u << 10 | 22u;
    uint32_t words[24];
    volatile uint32_t last[16] = {0}, per_amp[6][24] = {{0}};
    const uint32_t errors[] = {1u << 9, 1u << 10, 1u << 12, 1u << 13, GENI_M_ILLEGAL_CMD};
    for (unsigned i = 0; i < sizeof errors / sizeof *errors; ++i) {
        g.phase = GeniWriteDone; g.failure_valid = 0;
        f.r[GENI_M_IRQ_STATUS / 4] = errors[i] | GENI_M_CMD_DONE | GENI_M_CMD_FAILURE;
        f.r[GENI_M_GP_LENGTH / 4] = i; f.r[GENI_IOS / 4] = i & 3;
        const uint32_t status = f.r[GENI_M_IRQ_STATUS / 4];
        f.poison_clear = 1;
        assert(geni_i2c_poll(&g) == GeniFailed);
        assert(g.error == GeniErrBus && g.error_status == status && g.phase == GeniIdle);
        assert(g.failure_valid && g.failure_phase == GeniWriteDone);
        assert(g.failure_gp_length == i && g.failure_ios == (i & 3));
        assert(f.r[GENI_M_IRQ_STATUS / 4] == 0 && f.r[GENI_M_GP_LENGTH / 4] == 0xdead);
        snapshot(&g, 2, i & 1, words);
        assert(words[16] == i && words[17] == (i & 3));
    }
    /* Two different addresses must survive independently; latest legacy stays compatible. */
    g.address = 0x40; snapshot(&g, 2, 0, words);
    assert(audio_i2c_publish(words, 0, 6, last, per_amp));
    uint32_t saved[24];
    for (unsigned i = 0; i < 24; ++i) saved[i] = per_amp[0][i];
    g.address = 0x42; g.failure_gp_length = 99; snapshot(&g, 2, 1, words);
    assert(audio_i2c_publish(words, 1, 6, last, per_amp));
    for (unsigned i = 0; i < 24; ++i) assert(per_amp[0][i] == saved[i]);
    assert(((per_amp[0][0] >> 8) & 255) == 0x40 && ((per_amp[1][0] >> 8) & 255) == 0x42);
    assert(per_amp[0][18] == 0 && per_amp[1][18] == 1 && per_amp[1][16] == 99);
    for (unsigned i = 0; i < 16; ++i) assert(last[i] == words[i]);
    assert(!audio_i2c_publish(words, 6, 6, last, per_amp));
    assert(per_amp[2][0] == 0 && per_amp[5][0] == 0);
    /* A new command clears stale evidence; timeout locks evidence before CANCEL/ABORT. */
    f.poison_clear = 0; f.poison_cancel = 1;
    const uint8_t cmd[] = {0, 0, 0, 0};
    assert(geni_i2c_start_read_bytes(&g, cmd, 4, 4) == 0 && !g.failure_valid && !g.error_status);
    f.r[GENI_M_GP_LENGTH / 4] = 7; f.r[GENI_IOS / 4] = 1;
    assert(geni_i2c_timeout(&g) == GeniPending && g.phase == GeniCancelling);
    assert(geni_i2c_timeout(&g) == GeniPending && g.phase == GeniAborting);
    assert(geni_i2c_timeout(&g) == GeniFailed && g.error == GeniErrTimeout && g.timeouts == 1);
    assert(g.failure_phase == GeniTxWait && g.failure_gp_length == 7 && g.failure_ios == 1);
    snapshot(&g, 3, 0, words); assert(words[16] == 7 && words[17] == 1);
    /* Refused starts must describe the current phase/levels, not the preceding timeout. */
    g.phase = GeniReadDone; f.r[GENI_M_GP_LENGTH / 4] = 88; f.r[GENI_IOS / 4] = 2;
    assert(geni_i2c_start_read_bytes(&g, cmd, 4, 4) != 0);
    snapshot(&g, 1, 0, words); assert(words[16] == 88 && words[17] == 2);
    /* Successful read path is unchanged and does not manufacture a failure. */
    g.phase = GeniIdle;
    assert(geni_i2c_start_read_bytes(&g, cmd, 4, 4) == 0 && !g.failure_valid);
    f.r[GENI_M_IRQ_STATUS / 4] = GENI_M_TX_WATERMARK | GENI_M_CMD_DONE;
    assert(geni_i2c_poll(&g) == GeniPending && g.phase == GeniReadDone);
    f.r[GENI_RX_FIFO_STATUS / 4] = 1; f.r[GENI_RX_FIFO / 4] = 0x44332211;
    f.r[GENI_M_IRQ_STATUS / 4] = GENI_M_CMD_DONE;
    assert(geni_i2c_poll(&g) == GeniDone && g.rx == 0x44332211 && !g.failure_valid);
    /* Buffered writes use the other command-start entry point. */
    const uint8_t buffer[12] = {0}; g.failure_valid = 1;
    f.r[GENI_TX_FIFO_STATUS / 4] = 0;
    assert(geni_i2c_start_write_buffer(&g, buffer, sizeof buffer) == 0 && !g.failure_valid);
    unsigned written = f.fifo_writes;
    assert(geni_i2c_event(&g, GENI_M_TX_WATERMARK | GENI_M_CMD_DONE) == GeniDone);
    assert(f.fifo_writes == written + 3);
    g.phase = GeniReadDone; g.failure_valid = 0;
    f.r[GENI_M_GP_LENGTH / 4] = 11; f.r[GENI_IOS / 4] = 3;
    assert(geni_i2c_event(&g, GENI_M_CMD_FAILURE | (1u << 10)) == GeniPending);
    assert(g.phase == GeniErrorWait && g.failure_phase == GeniReadDone);
    f.r[GENI_M_GP_LENGTH / 4] = 99; f.r[GENI_IOS / 4] = 0;
    assert(geni_i2c_event(&g, GENI_M_CMD_DONE) == GeniFailed);
    assert(g.error_status == (GENI_M_CMD_FAILURE | (1u << 10)));
    assert(g.failure_phase == GeniReadDone && g.failure_gp_length == 11 && g.failure_ios == 3);
    /* All original phases, including the real amp phase=GeniWriteDone (meta
     * 0x82204202), keep their first snapshot across IRQ clear and cancellation. */
    for (unsigned phase = GeniTxWait; phase <= GeniReadDone; ++phase) {
        for (unsigned cancel = 0; cancel < 2; ++cancel) {
            g.phase = GeniIdle;
            assert(geni_i2c_start_read_bytes(&g, cmd, 4, 4) == 0);
            g.phase = (uint8_t)phase;
            f.poison_clear = f.poison_cancel = 1;
            f.r[GENI_M_GP_LENGTH / 4] = 17; f.r[GENI_IOS / 4] = 7;
            f.r[GENI_M_IRQ_STATUS / 4] = 0x40000400u;
            const unsigned writes = f.fifo_writes, reads = f.fifo_reads;
            assert(geni_i2c_poll(&g) == GeniPending && g.phase == GeniErrorWait);
            assert(geni_i2c_start_read_bytes(&g, cmd, 4, 4) == -1);
            assert(f.fifo_writes == writes && f.fifo_reads == reads);
            if (cancel) {
                assert(geni_i2c_timeout(&g) == GeniPending && g.phase == GeniCancelling);
                f.r[GENI_M_IRQ_STATUS / 4] = GENI_M_CMD_CANCEL;
            } else f.r[GENI_M_IRQ_STATUS / 4] = GENI_M_CMD_DONE;
            assert(geni_i2c_poll(&g) == GeniFailed && g.error == GeniErrBus);
            snapshot(&g, 2, 1, words);
            assert(words[1] == 0x40000400u && words[16] == 17 && words[17] == 7);
            assert(((words[0] >> 20) & 15) == phase);
        }
    }
    puts("Audio I2C: pre-clear/pre-cancel latch, phase, per-amp isolation, bounds, read-only snapshot, delayed error completion PASS");
    return 0;
}
