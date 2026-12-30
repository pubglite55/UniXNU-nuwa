/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#ifndef NUWA_AUDIO_I2C_CLOCK_H
#define NUWA_AUDIO_I2C_CLOCK_H
#include "GeniI2c.h"
#include "TouchBoard.h"

/* Linux v6.12 geni-se.h and i2c-qcom-geni.c. nuwa recovery also selects 400 kHz.
 * Only the private SE is written. GCC DFS tables and shared clock votes are not.
 * Return: 0 ready, 1 wrong protocol/interface, 2 active command, 3 unknown source,
 * 4 register readback failed. This is configuration validation, not a NACK cure.
 * words: result, pre SEL/CLK/SCL, DFSR, selected level, source Hz,
 * post SEL/CLK/SCL, pre STATUS, source CFG/M/N, post STATUS, reserved.
 * The caller publishes a valid bit in word 0 after copying the other words. */
#define NUWA_I2C_STATUS 0x40u
#define NUWA_I2C_CLK_SEL 0x7cu
#define NUWA_I2C_ACTIVE (1u | (1u << 12))
#define NUWA_I2C_CLK_400K 0x21u
#define NUWA_I2C_SCL_400K ((5u << 20) | (12u << 10) | 24u)
#define NUWA_I2C_SCL_MASK 0x3fffffffu /* HIGH[29:20], LOW[19:10], CYCLE[9:0] */

static inline int nuwa_audio_i2c_clock(const GeniIo *se, const GeniIo *rcg, uint32_t words[16]) {
    for (unsigned i = 0; i < 16; ++i) words[i] = 0;
    words[1] = se->read(se->ctx, NUWA_I2C_CLK_SEL);
    words[2] = se->read(se->ctx, GENI_CLK_CFG);
    words[3] = se->read(se->ctx, GENI_SCL_COUNTERS);
    words[4] = rcg->read(rcg->ctx, TB_RCG_DFSR_CMD);
    words[5] = UINT32_MAX;
    words[10] = se->read(se->ctx, NUWA_I2C_STATUS);
    if (((se->read(se->ctx, GENI_FW_REVISION) >> 8) & 255u) != GENI_PROTO_I2C ||
        (se->read(se->ctx, GENI_IF_DISABLE) & 1u)) return (int)(words[0] = 1);
    if (words[10] & NUWA_I2C_ACTIVE) return (int)(words[0] = 2);

    unsigned level = words[1] & 7u;
    if (words[4] & 1u) {
        /* Prefer the existing selection when already 19.2 MHz. Otherwise search
         * the firmware's table, never assume index zero or rewrite its entries. */
        for (unsigned n = 0; n < TB_DFS_LEVELS; ++n) {
            const unsigned l = (level + n) % TB_DFS_LEVELS;
            const uint32_t cfg = rcg->read(rcg->ctx, TB_RCG_PERF_CFG(l));
            const uint32_t m = rcg->read(rcg->ctx, TB_RCG_PERF_M(l));
            const uint32_t nn = rcg->read(rcg->ctx, TB_RCG_PERF_N(l));
            if (tb_dfs_level_hz(cfg, m, nn) != 19200000ULL) continue;
            words[5] = l; words[6] = 19200000u;
            words[11] = cfg; words[12] = m; words[13] = nn;
            break;
        }
        if (words[5] == UINT32_MAX) return (int)(words[0] = 3);
        level = words[5];
    } else {
        /* In non-DFS mode the current RCG configuration is authoritative. Do
         * not select a fictitious DFS table or retune a shared GCC source. */
        words[11] = rcg->read(rcg->ctx, TB_RCG_CFG);
        words[12] = rcg->read(rcg->ctx, 0x8u);
        words[13] = rcg->read(rcg->ctx, 0xcu);
        const uint64_t hz = tb_dfs_level_hz(words[11], words[12], words[13]);
        words[6] = hz <= UINT32_MAX ? (uint32_t)hz : 0;
        if (hz != 19200000ULL) return (int)(words[0] = 3);
    }
    if (se->read(se->ctx, NUWA_I2C_STATUS) & NUWA_I2C_ACTIVE) return (int)(words[0] = 2);
    /* Retain the old cold-engine setup, but apply the clock contract even if
     * firmware left nonzero divider/timing registers. No transfer starts here. */
    if (!(words[2] & 1u) || !words[3]) {
        se->write(se->ctx, 0x28u, se->read(se->ctx, 0x28u) | 0x7fu);
        se->write(se->ctx, 0xe30u, se->read(se->ctx, 0xe30u) | 0xfu);
        se->write(se->ctx, 0x24u, 0x7fu);
        se->write(se->ctx, 0x20u, 1u);
        se->write(se->ctx, 0xe18u, 0u);
    }
    if (words[4] & 1u) se->write(se->ctx, NUWA_I2C_CLK_SEL, (words[1] & ~7u) | level);
    se->write(se->ctx, GENI_CLK_CFG, NUWA_I2C_CLK_400K);
    se->write(se->ctx, GENI_SCL_COUNTERS, NUWA_I2C_SCL_400K);
    words[7] = se->read(se->ctx, NUWA_I2C_CLK_SEL);
    words[8] = se->read(se->ctx, GENI_CLK_CFG);
    words[9] = se->read(se->ctx, GENI_SCL_COUNTERS);
    words[14] = se->read(se->ctx, NUWA_I2C_STATUS);
    if (((words[4] & 1u) && (words[7] & 7u) != level) ||
        (words[8] & 0xfff1u) != NUWA_I2C_CLK_400K || (words[9] & NUWA_I2C_SCL_MASK) != NUWA_I2C_SCL_400K ||
        (words[14] & NUWA_I2C_ACTIVE)) return (int)(words[0] = 4);
    return 0;
}
#endif
