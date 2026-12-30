/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#include "NuwaAudioI2cClock.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct Fake {uint32_t r[0x1000 / 4], writes, drop, status_reads, forced_timing; int late_busy;};
static uint32_t read_reg(void *ctx, uint32_t reg) {
    struct Fake *f = ctx;
    assert(reg < sizeof f->r && !(reg & 3));
    if (reg == NUWA_I2C_STATUS && ++f->status_reads > 1 && f->late_busy) return 1;
    return f->r[reg / 4] | (reg == GENI_SCL_COUNTERS ? f->forced_timing : 0);
}
static void write_reg(void *ctx, uint32_t reg, uint32_t value) {
    struct Fake *f = ctx;
    assert(reg == NUWA_I2C_CLK_SEL || reg == GENI_CLK_CFG || reg == GENI_SCL_COUNTERS ||
           reg == 0x28 || reg == 0xe30 || reg == 0x24 || reg == 0x20 || reg == 0xe18);
    ++f->writes;
    if (reg != f->drop) f->r[reg / 4] = value;
}
static void reset(struct Fake *se, struct Fake *rcg) {
    memset(se, 0, sizeof *se); memset(rcg, 0, sizeof *rcg);
    se->drop = UINT32_MAX;
    se->r[GENI_FW_REVISION / 4] = GENI_PROTO_I2C << 8;
    se->r[NUWA_I2C_CLK_SEL / 4] = 0x80 | 2;
    se->r[GENI_CLK_CFG / 4] = 0x21;
    se->r[GENI_SCL_COUNTERS / 4] = 0x502c16; /* observed old nonzero config */
    rcg->r[TB_RCG_DFSR_CMD / 4] = 1;
    for (unsigned i = 0; i < 8; ++i) rcg->r[TB_RCG_PERF_CFG(i) / 4] = 1u << 8 | 11u; /* 100 MHz */
    rcg->r[TB_RCG_PERF_CFG(5) / 4] = 1; /* XO / 1 = 19.2 MHz */
}
int main(void) {
    struct Fake se, rcg;
    const GeniIo sio = {read_reg, write_reg, &se}, rio = {read_reg, NULL, &rcg};
    uint32_t d[16];
    reset(&se, &rcg);
    assert(!nuwa_audio_i2c_clock(&sio, &rio, d));
    assert(se.writes == 3 && !rcg.writes && d[1] == 0x82 && d[3] == 0x502c16);
    assert(d[5] == 5 && d[6] == 19200000 && d[7] == 0x85 && d[8] == 0x21 && d[9] == 0x503018);
    /* Already correct source is retained; wrong but nonzero timings are repaired. */
    reset(&se, &rcg); se.r[NUWA_I2C_CLK_SEL / 4] = 5;
    assert(!nuwa_audio_i2c_clock(&sio, &rio, d) && d[5] == 5);
    /* Unsupported source, wrong protocol/FIFO and active commands perform zero writes. */
    reset(&se, &rcg); rcg.r[TB_RCG_PERF_CFG(5) / 4] = 0x701;
    assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 3 && !se.writes);
    reset(&se, &rcg); se.r[GENI_FW_REVISION / 4] = 2u << 8;
    assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 1 && !se.writes);
    reset(&se, &rcg); se.r[GENI_IF_DISABLE / 4] = 1;
    assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 1 && !se.writes);
    for (unsigned bit = 0; bit <= 12; bit += 12) {
        reset(&se, &rcg); se.r[NUWA_I2C_STATUS / 4] = 1u << bit;
        assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 2 && !se.writes);
    }
    reset(&se, &rcg); se.late_busy = 1;
    assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 2 && !se.writes);
    /* Acknowledged SE write values, not just the intended constants. */
    const uint32_t regs[] = {NUWA_I2C_CLK_SEL, GENI_CLK_CFG, GENI_SCL_COUNTERS};
    for (unsigned i = 0; i < 3; ++i) {
        reset(&se, &rcg); se.drop = regs[i]; se.r[GENI_CLK_CFG / 4] = 0x31;
        assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 4);
    }
    /* Reserved timing bits do not turn a functional readback match into failure. */
    reset(&se, &rcg); se.forced_timing = 0xc0000000u;
    assert(!nuwa_audio_i2c_clock(&sio, &rio, d) && d[9] == 0xc0503018u);
    reset(&se, &rcg); se.r[GENI_CLK_CFG / 4] = 0; se.r[GENI_SCL_COUNTERS / 4] = 0;
    assert(!nuwa_audio_i2c_clock(&sio, &rio, d) && se.writes == 8);
    assert(se.r[0x20 / 4] == 1 && se.r[0x24 / 4] == 0x7f);
    /* A non-DFS clock must itself be 19.2 MHz; no GCC reprogramming. */
    reset(&se, &rcg); rcg.r[TB_RCG_DFSR_CMD / 4] = 0; rcg.r[TB_RCG_CFG / 4] = 1;
    assert(!nuwa_audio_i2c_clock(&sio, &rio, d) && se.writes == 2 && d[5] == UINT32_MAX && d[7] == 0x82);
    reset(&se, &rcg); rcg.r[TB_RCG_DFSR_CMD / 4] = 0; rcg.r[TB_RCG_CFG / 4] = 0x10b;
    assert(nuwa_audio_i2c_clock(&sio, &rio, d) == 3 && !se.writes);
    puts("nuwa I2C clock: stale config, DFS/non-DFS, busy/protocol refusal, cold setup, write failures PASS");
    return 0;
}
