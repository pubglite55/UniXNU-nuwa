/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/*
 * Pure nuwa (Xiaomi 13 Pro, SM8550) NXP SN-NCI hardware and protocol core.
 *
 * Sources: nuwa-sm8550.dtsi nq@28 (qcom,sn-nci on qupv3_se0_i2c i2c@a80000),
 * pinctrl-sm8550.c / nuwa DTB pinmux, Linux gcc-sm8550.c, geni-se.h and
 * i2c-qcom-geni.c, and the NCI 1.0/2.0 control packet layout (3-byte header).
 * Nothing here touches hardware: the kernel probe owns MMIO and IRQ state.
 */
#ifndef NUWA_NFC_CORE_H
#define NUWA_NFC_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include "GeniI2c.h"
#include "NuwaUsbRetimerCore.h"
#include "TouchBoard.h"

/* nuwa-sm8550.dtsi: qupv3_se0_i2c = QUP1 SE0 at 0xa80000, wrapper 0xac0000. */
#define NUWA_NFC_I2C_ADDR 0x28u
#define NUWA_NFC_SE_BASE 0x00a80000ULL
#define NUWA_NFC_SE_SIZE 0x4000ULL
#define NUWA_NFC_WRAPPER_BASE 0x00ac0000ULL
#define NUWA_NFC_QUP_SMMU_SID 0xa3u

/* gcc-sm8550.c: gcc_qupv3_wrap1_s0_clk_src cmd_rcgr 0x18010; wrap1 branch votes
 * live in 0x52008 (bits 18..22), GPLL0 enable 0x52018. */
#define NUWA_NFC_GCC_BASE 0x00100000ULL
#define NUWA_NFC_GCC_RCG 0x18010u
#define NUWA_NFC_GCC_VOTE 0x52008u
#define NUWA_NFC_GCC_GPLL0_ENABLE 0x52018u
#define NUWA_NFC_GCC_GPLL0_MODE 0x0u
#define NUWA_NFC_GCC_VOTE_BITS ((1u << 18) | (1u << 19) | (1u << 20) | (1u << 21) | (1u << 22))
#define NUWA_NFC_HALT_CORE_2X 0x23294u
#define NUWA_NFC_HALT_CORE 0x23284u
#define NUWA_NFC_HALT_M_AHB 0x2327cu
#define NUWA_NFC_HALT_S_AHB 0x23280u
#define NUWA_NFC_HALT_S0 0x18004u

/* TLMM (pinctrl@f100000): GPIO28/29 = qup1_se0 (function selector 1, pull-up,
 * 2 mA); GPIO30 VEN, GPIO12 FIRM, GPIO31 CLKREQ and GPIO55 IRQ are GPIO mode.
 * pinctrl-sm8550.c PINGROUP(30, qup1_se0) keeps the NFC pinmux at gpio mode. */
#define NUWA_NFC_TLMM_BASE 0x0f100000ULL
#define NUWA_NFC_GPIO_SDA 28u
#define NUWA_NFC_GPIO_SCL 29u
#define NUWA_NFC_GPIO_VEN 30u
#define NUWA_NFC_GPIO_FIRM 12u
#define NUWA_NFC_GPIO_CLKREQ 31u
#define NUWA_NFC_GPIO_IRQ 55u
#define NUWA_NFC_FUNC_QUP1_SE0 1u
#define NUWA_NFC_PIN_CTL_I2C ((NUWA_NFC_FUNC_QUP1_SE0 << 2) | 3u) /* func 1, pull-up, 2 mA */
#define NUWA_NFC_PIN_CTL_OUTPUT (1u << 9)                         /* GPIO, output, 2 mA, no pull */
#define NUWA_NFC_PIN_CTL_INPUT_PULLDOWN 1u
#define NUWA_NFC_PIN_CTL_INPUT_NOPULL 0u                          /* DTS bias-disable */
#define NUWA_NFC_IRQ_CFG_BASE ((3u << 5) | (1u << 2) | (1u << 1) | (1u << 4)) /* AP, rising */

/* GIC SPI 353 (i2c@a80000 interrupts <0 0x161 4>) and shared TLMM summary SPI 208. */
#define NUWA_NFC_GIC_SPI 353u
#define NUWA_NFC_TLMM_SPI 208u
#define NUWA_NFC_GIC_INTID (32u + NUWA_NFC_GIC_SPI)
#define NUWA_NFC_TLMM_INTID (32u + NUWA_NFC_TLMM_SPI)

/* RPMh: L15B 1.8V is the shared rail voted as ldob15 in AudioProbe/WifiProbe.
 * RPMH_LN_BB_CLK2 (clocks = <&rpmhcc 2>, "nfc_ref_clk") has no verified cmd-db
 * resource name in this tree yet and is intentionally not voted here. */
#define NUWA_NFC_RPMH_CMD_DB_BASE 0x81c60000ULL
#define NUWA_NFC_RPMH_CMD_DB_SIZE 0x20000u
#define NUWA_NFC_RPMH_RSC_BASE 0x17a20000ULL
#define NUWA_NFC_RPMH_RSC_SIZE 0x10000u
#define NUWA_NFC_RPMH_TCS_OFFSET 0xd00u
#define NUWA_NFC_RPMH_TCS 2u
#define NUWA_NFC_RAIL_NAME "ldob15"
#define NUWA_NFC_RAIL_MV 1800u
#define NUWA_NFC_RAIL_MODE_HPM 7u

/* 1 MHz I2C timing from i2c-qcom-geni.c at 19.2 MHz: divider 1, high 2, low 8,
 * cycle 18. GENI_CLK_CFG = (div << 4) | clk_en; SCL_COUNTERS packs high/low/cycle. */
#define NUWA_NFC_I2C_STATUS 0x40u
#define NUWA_NFC_I2C_CLK_SEL 0x7cu
#define NUWA_NFC_I2C_ACTIVE (1u | (1u << 12))
#define NUWA_NFC_I2C_CLK_CFG_1M 0x11u
#define NUWA_NFC_I2C_SCL_1M ((2u << 20) | (8u << 10) | 18u)
#define NUWA_NFC_I2C_SCL_MASK 0x3fffffffu

enum NuwaNfcError {
    NuwaNfcOk = 0,
    NuwaNfcErrArg = -1,
    NuwaNfcErrCap = -2,
    NuwaNfcErrOverflow = -3,
    NuwaNfcErrFragMismatch = -4,
    NuwaNfcErrTooManyFragments = -5,
    NuwaNfcErrTimeout = -6,
    NuwaNfcErrNciStatus = -7,
    NuwaNfcErrUnexpected = -8,
    NuwaNfcErrTransport = -9,
};

enum NuwaNfcGateDecision {
    kNuwaNfcGateAllow = 0,
    kNuwaNfcGateDenyNotNuwa,
    kNuwaNfcGateDenyNoSnNci,
    kNuwaNfcGateDenyUsbRetimerConflict,
    kNuwaNfcGateDenyNoRequest,
};

struct NuwaNfcGateSignals {
    bool boardNuwa;           /* DT compatible/model identifies xiaomi,nuwa */
    bool hasSnNciAt0x28;      /* DT qcom,sn-nci at i2c@a80000@0x28 */
    bool hasSe0I2c;           /* DT qcom,geni-i2c at qupv3_se0 i2c@a80000 (stock nuwa ABL DTB has no nq@28 child) */
    bool usbRetimerAllowed;   /* NuwaUsbRetimerCore decision; must be false on nuwa+NFC */
    int request;              /* 0 none, 1 RESET+INIT, 2 +RF_DISCOVERY */
};

static inline int nuwa_nfc_gate_decision(const struct NuwaNfcGateSignals *signals)
{
    if (!signals)
        return kNuwaNfcGateDenyNoRequest;
    if (!signals->boardNuwa)
        return kNuwaNfcGateDenyNotNuwa;
    if (!signals->hasSnNciAt0x28 && !(signals->boardNuwa && signals->hasSe0I2c))
        return kNuwaNfcGateDenyNoSnNci;
    if (signals->usbRetimerAllowed)
        return kNuwaNfcGateDenyUsbRetimerConflict;
    if (signals->request < 1 || signals->request > 2)
        return kNuwaNfcGateDenyNoRequest;
    return kNuwaNfcGateAllow;
}

static inline bool nuwa_nfc_request_allowed(const struct NuwaNfcGateSignals *signals)
{
    return nuwa_nfc_gate_decision(signals) == kNuwaNfcGateAllow;
}

/* 1 MHz GENI clock contract for SE0. Mirrors NuwaAudioI2cClock.h's status and
 * word layout without changing the 400 kHz AudioProbe contract.
 * Return: 0 ready, 1 wrong protocol/interface, 2 active command, 3 unsupported
 * source (not 19.2 MHz), 4 register readback failed.
 * words: result, pre CLK_SEL/CLK_CFG/SCL, pre DFSR_CMD, level/source Hz, post
 * CLK_SEL/CLK_CFG/SCL, pre STATUS, source CFG/M/N, post STATUS, reserved. */
static inline int nuwa_nfc_i2c_clock(const GeniIo *se, const GeniIo *rcg, uint32_t words[16])
{
    if (!se || !se->read || !se->write || !rcg || !rcg->read || !words)
        return NuwaNfcErrArg;
    for (unsigned i = 0; i < 16; ++i)
        words[i] = 0;
    words[1] = se->read(se->ctx, NUWA_NFC_I2C_CLK_SEL);
    words[2] = se->read(se->ctx, GENI_CLK_CFG);
    words[3] = se->read(se->ctx, GENI_SCL_COUNTERS);
    words[4] = rcg->read(rcg->ctx, TB_RCG_DFSR_CMD);
    words[5] = UINT32_MAX;
    words[10] = se->read(se->ctx, NUWA_NFC_I2C_STATUS);
    if (((se->read(se->ctx, GENI_FW_REVISION) >> 8) & 255u) != GENI_PROTO_I2C ||
        (se->read(se->ctx, GENI_IF_DISABLE) & 1u))
        return (int)(words[0] = 1u);
    if (words[10] & NUWA_NFC_I2C_ACTIVE)
        return (int)(words[0] = 2u);

    unsigned level = words[1] & 7u;
    if (words[4] & 1u) {
        /* Prefer the selected level when it already runs at 19.2 MHz; otherwise
         * search the firmware table without rewriting it. */
        for (unsigned n = 0; n < TB_DFS_LEVELS; ++n) {
            const unsigned l = (level + n) % TB_DFS_LEVELS;
            const uint32_t cfg = rcg->read(rcg->ctx, TB_RCG_PERF_CFG(l));
            const uint32_t m = rcg->read(rcg->ctx, TB_RCG_PERF_M(l));
            const uint32_t nn = rcg->read(rcg->ctx, TB_RCG_PERF_N(l));
            if (tb_dfs_level_hz(cfg, m, nn) != 19200000ULL)
                continue;
            words[5] = l;
            words[6] = 19200000u;
            words[11] = cfg;
            words[12] = m;
            words[13] = nn;
            break;
        }
        if (words[5] == UINT32_MAX)
            return (int)(words[0] = 3u);
        level = words[5];
    } else {
        words[11] = rcg->read(rcg->ctx, TB_RCG_CFG);
        words[12] = rcg->read(rcg->ctx, 0x8u);
        words[13] = rcg->read(rcg->ctx, 0xcu);
        const uint64_t hz = tb_dfs_level_hz(words[11], words[12], words[13]);
        words[6] = hz <= UINT32_MAX ? (uint32_t)hz : 0;
        if (hz != 19200000ULL)
            return (int)(words[0] = 3u);
    }
    if (se->read(se->ctx, NUWA_NFC_I2C_STATUS) & NUWA_NFC_I2C_ACTIVE)
        return (int)(words[0] = 2u);

    if (!(words[2] & 1u) || !words[3]) {
        se->write(se->ctx, 0x28u, se->read(se->ctx, 0x28u) | 0x7fu);
        se->write(se->ctx, 0xe30u, se->read(se->ctx, 0xe30u) | 0xfu);
        se->write(se->ctx, 0x24u, 0x7fu);
        se->write(se->ctx, 0x20u, 1u);
        se->write(se->ctx, 0xe18u, 0u);
    }
    if (words[4] & 1u)
        se->write(se->ctx, NUWA_NFC_I2C_CLK_SEL, (words[1] & ~7u) | level);
    se->write(se->ctx, GENI_CLK_CFG, NUWA_NFC_I2C_CLK_CFG_1M);
    se->write(se->ctx, GENI_SCL_COUNTERS, NUWA_NFC_I2C_SCL_1M);
    words[7] = se->read(se->ctx, NUWA_NFC_I2C_CLK_SEL);
    words[8] = se->read(se->ctx, GENI_CLK_CFG);
    words[9] = se->read(se->ctx, GENI_SCL_COUNTERS);
    words[14] = se->read(se->ctx, NUWA_NFC_I2C_STATUS);
    if (((words[4] & 1u) && (words[7] & 7u) != level) ||
        (words[8] & 0xfff1u) != NUWA_NFC_I2C_CLK_CFG_1M ||
        (words[9] & NUWA_NFC_I2C_SCL_MASK) != NUWA_NFC_I2C_SCL_1M ||
        (words[14] & NUWA_NFC_I2C_ACTIVE))
        return (int)(words[0] = 4u);
    return 0;
}

struct NuwaNfcGpioOps {
    void (*set_output)(void *ctx, unsigned gpio, int level);
    void (*delay_ms)(void *ctx, unsigned ms);
};

/* Normal NCI boot: FIRM low, VEN low pulse, VEN high wait for boot ROM.
 * Firmware-download mode keeps FIRM high into reset release (unused by the
 * pure-kernel NCI-only probe, kept for the host test). CLKREQ stays an input. */
static inline int nuwa_nfc_power_up(const struct NuwaNfcGpioOps *ops, void *ctx, bool firmware_download)
{
    if (!ops || !ops->set_output)
        return NuwaNfcErrArg;
    ops->set_output(ctx, NUWA_NFC_GPIO_VEN, 0);
    ops->set_output(ctx, NUWA_NFC_GPIO_FIRM, firmware_download ? 1 : 0);
    if (ops->delay_ms) ops->delay_ms(ctx, 5);
    ops->set_output(ctx, NUWA_NFC_GPIO_VEN, 1);
    if (ops->delay_ms) ops->delay_ms(ctx, 20);
    return NuwaNfcOk;
}

static inline int nuwa_nfc_power_down(const struct NuwaNfcGpioOps *ops, void *ctx)
{
    if (!ops || !ops->set_output)
        return NuwaNfcErrArg;
    ops->set_output(ctx, NUWA_NFC_GPIO_VEN, 0);
    ops->set_output(ctx, NUWA_NFC_GPIO_FIRM, 0);
    if (ops->delay_ms) ops->delay_ms(ctx, 5);
    return NuwaNfcOk;
}

/* NCI packets: byte0 = MT[7:5] | PBF[4] | GID[3:0], byte1 = OID (control) or
 * MID (data), byte2 = payload length of this fragment (0..255). */
#define NUWA_NFC_HEADER_LEN 3u
#define NUWA_NFC_MAX_FRAG_PAYLOAD 255u
#define NUWA_NFC_MAX_PACKET 512u
#define NUWA_NFC_MAX_FRAGMENTS 64u

enum NuwaNfcMt {
    NuwaNfcMtData = 0,
    NuwaNfcMtCommand = 1,
    NuwaNfcMtResponse = 2,
    NuwaNfcMtNotification = 3,
};

enum NuwaNfcGid {
    NuwaNfcGidCore = 0,
    NuwaNfcGidRf = 1,
};

enum NuwaNfcOid {
    NuwaNfcOidCoreReset = 0,
    NuwaNfcOidCoreInit = 1,
    NuwaNfcOidRfDiscover = 3,
};

enum NuwaNfcFeedResult {
    NuwaNfcNeedMore = 0,
    NuwaNfcPacketReady = 1,
};

struct NuwaNfcPacket {
    uint8_t mt;
    uint8_t gid;
    uint8_t oid;
    bool pbf;
    uint16_t payload_len;
    uint8_t payload[NUWA_NFC_MAX_PACKET];
};

static inline uint8_t nuwa_nfc_header0(uint8_t mt, bool pbf, uint8_t gid)
{
    return (uint8_t)(((mt & 7u) << 5) | (pbf ? 0x10u : 0u) | (gid & 0x0fu));
}

/* Splits a logical NCI message into PBF-tagged fragments, each at most
 * max_frag payload bytes, and writes the concatenated wire frames to out.
 * Returns bytes written, or a negative NuwaNfcError. */
static inline int nuwa_nfc_fragment_packet(uint8_t mt, uint8_t gid, uint8_t oid,
                                           const uint8_t *payload, unsigned payload_len,
                                           unsigned max_frag, uint8_t *out, unsigned out_cap,
                                           unsigned *fragments_out)
{
    if (!out || !max_frag || max_frag > NUWA_NFC_MAX_FRAG_PAYLOAD || (payload_len && !payload))
        return NuwaNfcErrArg;
    unsigned offset = 0, pos = 0, count = 0;
    for (;;) {
        const unsigned remain = payload_len - offset;
        const unsigned chunk = remain > max_frag ? max_frag : remain;
        const bool more = offset + chunk < payload_len;
        const unsigned frame_len = NUWA_NFC_HEADER_LEN + chunk;
        if (pos + frame_len > out_cap)
            return NuwaNfcErrCap;
        out[pos++] = nuwa_nfc_header0(mt, more, gid);
        out[pos++] = oid;
        out[pos++] = (uint8_t)chunk;
        for (unsigned i = 0; i < chunk; ++i)
            out[pos++] = payload[offset + i];
        offset += chunk;
        ++count;
        if (offset >= payload_len)
            break;
    }
    if (fragments_out)
        *fragments_out = count;
    return (int)pos;
}

static inline int nuwa_nfc_build_core_reset(uint8_t *out, unsigned cap)
{
    const uint8_t reset_type = 0x00u; /* NCI_RESET_KEEP_CONFIG */
    return nuwa_nfc_fragment_packet(NuwaNfcMtCommand, NuwaNfcGidCore, NuwaNfcOidCoreReset,
                                    &reset_type, 1, NUWA_NFC_MAX_FRAG_PAYLOAD, out, cap, 0);
}

static inline int nuwa_nfc_build_core_init(uint8_t *out, unsigned cap)
{
    return nuwa_nfc_fragment_packet(NuwaNfcMtCommand, NuwaNfcGidCore, NuwaNfcOidCoreInit,
                                    0, 0, NUWA_NFC_MAX_FRAG_PAYLOAD, out, cap, 0);
}

/* Minimal RF_DISCOVER: one configuration, NFC-A passive poll (0x00). */
static inline int nuwa_nfc_build_rf_discover_nfc_a_poll(uint8_t *out, unsigned cap)
{
    const uint8_t payload[2] = {0x01u, 0x00u};
    return nuwa_nfc_fragment_packet(NuwaNfcMtCommand, NuwaNfcGidRf, NuwaNfcOidRfDiscover,
                                    payload, 2, NUWA_NFC_MAX_FRAG_PAYLOAD, out, cap, 0);
}

struct NuwaNfcReassembler {
    uint8_t hdr[NUWA_NFC_HEADER_LEN];
    uint8_t hdr_len;
    uint8_t frag[NUWA_NFC_MAX_FRAG_PAYLOAD];
    uint8_t frag_len;
    bool assembling;
    uint8_t msg_mt, msg_gid, msg_oid;
    uint8_t msg[NUWA_NFC_MAX_PACKET];
    uint16_t msg_len;
    unsigned frag_count;
    uint32_t rx_packets, rx_fragments, rx_errors;
};

static inline void nuwa_nfc_reasm_init(struct NuwaNfcReassembler *r)
{
    if (!r)
        return;
    for (unsigned i = 0; i < (unsigned)sizeof *r; ++i)
        ((uint8_t *)r)[i] = 0;
}

/* Feeds raw wire bytes (possibly partial header, partial payload, multiple
 * fragments) and returns NuwaNfcPacketReady when a complete logical packet is
 * assembled, NuwaNfcNeedMore otherwise, or a negative NuwaNfcError. */
static inline int nuwa_nfc_reasm_feed(struct NuwaNfcReassembler *r, const uint8_t *data, unsigned len,
                                      unsigned *consumed, struct NuwaNfcPacket *out)
{
    if (!r || !consumed || (!data && len))
        return NuwaNfcErrArg;
    *consumed = 0;
    for (;;) {
        if (r->hdr_len < NUWA_NFC_HEADER_LEN) {
            if (*consumed >= len)
                return NuwaNfcNeedMore;
            r->hdr[r->hdr_len++] = data[(*consumed)++];
            continue;
        }
        const unsigned expected = r->hdr[2];
        if (r->frag_len < expected) {
            if (*consumed >= len)
                return NuwaNfcNeedMore;
            r->frag[r->frag_len++] = data[(*consumed)++];
            continue;
        }
        const uint8_t mt = (uint8_t)((r->hdr[0] >> 5) & 7u);
        const bool pbf = (r->hdr[0] & 0x10u) != 0;
        const uint8_t gid = (uint8_t)(r->hdr[0] & 0x0fu);
        const uint8_t oid = r->hdr[1];
        r->hdr_len = 0;
        r->frag_len = 0;
        if (r->assembling) {
            if (mt != r->msg_mt || gid != r->msg_gid || oid != r->msg_oid) {
                ++r->rx_errors;
                r->assembling = false;
                r->msg_len = 0;
                r->frag_count = 0;
                return NuwaNfcErrFragMismatch;
            }
            if (r->frag_count >= NUWA_NFC_MAX_FRAGMENTS) {
                ++r->rx_errors;
                r->assembling = false;
                r->msg_len = 0;
                r->frag_count = 0;
                return NuwaNfcErrTooManyFragments;
            }
            if ((unsigned)r->msg_len + expected > NUWA_NFC_MAX_PACKET) {
                ++r->rx_errors;
                r->assembling = false;
                r->msg_len = 0;
                r->frag_count = 0;
                return NuwaNfcErrOverflow;
            }
            for (unsigned i = 0; i < expected; ++i)
                r->msg[r->msg_len + i] = r->frag[i];
            r->msg_len = (uint16_t)(r->msg_len + expected);
            ++r->frag_count;
            ++r->rx_fragments;
            if (pbf)
                continue;
            if (!out) {
                ++r->rx_errors;
                r->assembling = false;
                r->msg_len = 0;
                r->frag_count = 0;
                return NuwaNfcErrArg;
            }
            out->mt = r->msg_mt;
            out->gid = r->msg_gid;
            out->oid = r->msg_oid;
            out->pbf = false;
            out->payload_len = r->msg_len;
            for (unsigned i = 0; i < r->msg_len; ++i)
                out->payload[i] = r->msg[i];
            r->assembling = false;
            r->msg_len = 0;
            r->frag_count = 0;
            ++r->rx_packets;
            return NuwaNfcPacketReady;
        }
        if (pbf) {
            r->assembling = true;
            r->msg_mt = mt;
            r->msg_gid = gid;
            r->msg_oid = oid;
            r->msg_len = (uint16_t)expected;
            r->frag_count = 1;
            for (unsigned i = 0; i < expected; ++i)
                r->msg[i] = r->frag[i];
            ++r->rx_fragments;
            continue;
        }
        if (!out) {
            ++r->rx_errors;
            return NuwaNfcErrArg;
        }
        out->mt = mt;
        out->gid = gid;
        out->oid = oid;
        out->pbf = false;
        out->payload_len = (uint16_t)expected;
        for (unsigned i = 0; i < expected; ++i)
            out->payload[i] = r->frag[i];
        ++r->rx_fragments;
        ++r->rx_packets;
        return NuwaNfcPacketReady;
    }
}

enum NuwaNfcSmState {
    NuwaNfcSmIdle = 0,
    NuwaNfcSmNeedReset,
    NuwaNfcSmWaitResetRsp,
    NuwaNfcSmWaitResetNtf,
    NuwaNfcSmNeedInit,
    NuwaNfcSmWaitInitRsp,
    NuwaNfcSmNeedDiscover,
    NuwaNfcSmWaitDiscoverRsp,
    NuwaNfcSmDone,
    NuwaNfcSmFailed,
};

enum NuwaNfcCommandId {
    NuwaNfcCmdNone = 0,
    NuwaNfcCmdReset = 1,
    NuwaNfcCmdInit = 2,
    NuwaNfcCmdDiscover = 3,
};

struct NuwaNfcSm {
    uint8_t mode;                  /* 1 RESET+INIT, 2 +RF_DISCOVERY */
    uint8_t state;                 /* enum NuwaNfcSmState */
    uint8_t reset_rsp_seen;
    uint8_t reset_ntf_seen;
    uint8_t nci_status;
    uint8_t reset_ntf[8];
    uint8_t reset_ntf_len;
    int error;                     /* enum NuwaNfcError */
    uint64_t deadline_ms;
    uint32_t timeout_ms;
    uint32_t timeouts;
    uint32_t tx_frames;
    uint32_t rx_packets;
    uint8_t last_rx_mt, last_rx_gid, last_rx_oid;
    uint16_t last_rx_len;
};

static inline int nuwa_nfc_sm_fail(struct NuwaNfcSm *sm, int error)
{
    sm->error = error;
    sm->state = NuwaNfcSmFailed;
    return error;
}

static inline int nuwa_nfc_sm_start(struct NuwaNfcSm *sm, uint8_t mode, uint32_t timeout_ms)
{
    if (!sm)
        return NuwaNfcErrArg;
    for (unsigned i = 0; i < (unsigned)sizeof *sm; ++i)
        ((uint8_t *)sm)[i] = 0;
    if (mode < 1u || mode > 2u || !timeout_ms)
        return NuwaNfcErrArg;
    sm->mode = mode;
    sm->state = NuwaNfcSmNeedReset;
    sm->timeout_ms = timeout_ms;
    return NuwaNfcOk;
}

static inline bool nuwa_nfc_sm_terminal(const struct NuwaNfcSm *sm)
{
    return sm && (sm->state == NuwaNfcSmDone || sm->state == NuwaNfcSmFailed);
}

static inline bool nuwa_nfc_sm_done(const struct NuwaNfcSm *sm)
{
    return sm && sm->state == NuwaNfcSmDone && sm->error == NuwaNfcOk;
}

/* Returns >0 NuwaNfcCommandId and fills buf/len when a control command is due,
 * 0 when waiting/done/failed, or a negative NuwaNfcError. */
static inline int nuwa_nfc_sm_next_tx(struct NuwaNfcSm *sm, uint64_t now_ms,
                                      uint8_t *buf, unsigned cap, unsigned *len_out)
{
    if (!sm || !buf || !len_out)
        return NuwaNfcErrArg;
    *len_out = 0;
    int rc = 0;
    int cmd = NuwaNfcCmdNone;
    if (sm->state == NuwaNfcSmNeedReset) {
        rc = nuwa_nfc_build_core_reset(buf, cap);
        cmd = NuwaNfcCmdReset;
    } else if (sm->state == NuwaNfcSmNeedInit) {
        rc = nuwa_nfc_build_core_init(buf, cap);
        cmd = NuwaNfcCmdInit;
    } else if (sm->state == NuwaNfcSmNeedDiscover) {
        rc = nuwa_nfc_build_rf_discover_nfc_a_poll(buf, cap);
        cmd = NuwaNfcCmdDiscover;
    } else {
        return NuwaNfcCmdNone;
    }
    if (rc < 0)
        return nuwa_nfc_sm_fail(sm, rc);
    *len_out = (unsigned)rc;
    ++sm->tx_frames;
    sm->deadline_ms = now_ms + sm->timeout_ms;
    if (cmd == NuwaNfcCmdReset)
        sm->state = NuwaNfcSmWaitResetRsp;
    else if (cmd == NuwaNfcCmdInit)
        sm->state = NuwaNfcSmWaitInitRsp;
    else
        sm->state = NuwaNfcSmWaitDiscoverRsp;
    return cmd;
}

static inline int nuwa_nfc_sm_tx_failed(struct NuwaNfcSm *sm, int error)
{
    if (!sm)
        return NuwaNfcErrArg;
    if (nuwa_nfc_sm_terminal(sm))
        return sm->error;
    return nuwa_nfc_sm_fail(sm, error < 0 ? error : NuwaNfcErrTransport);
}

/* Feeds one complete logical packet to the RESET -> INIT -> RF_DISCOVER state
 * machine. Returns 0 (progress or unrelated notification ignored) or negative
 * NuwaNfcError (state becomes NuwaNfcSmFailed). */
static inline int nuwa_nfc_sm_rx(struct NuwaNfcSm *sm, const struct NuwaNfcPacket *pkt)
{
    if (!sm || !pkt)
        return NuwaNfcErrArg;
    if (nuwa_nfc_sm_terminal(sm))
        return sm->error;
    ++sm->rx_packets;
    sm->last_rx_mt = pkt->mt;
    sm->last_rx_gid = pkt->gid;
    sm->last_rx_oid = pkt->oid;
    sm->last_rx_len = pkt->payload_len;

    if (sm->state == NuwaNfcSmWaitResetRsp) {
        if (pkt->mt == NuwaNfcMtNotification && pkt->gid == NuwaNfcGidCore &&
            pkt->oid == NuwaNfcOidCoreReset) {
            const unsigned n = (unsigned)pkt->payload_len < (unsigned)sizeof sm->reset_ntf
                                   ? (unsigned)pkt->payload_len : (unsigned)sizeof sm->reset_ntf;
            for (unsigned i = 0; i < n; ++i)
                sm->reset_ntf[i] = pkt->payload[i];
            sm->reset_ntf_len = (uint8_t)n;
            sm->reset_ntf_seen = 1;
            if (sm->reset_rsp_seen)
                sm->state = NuwaNfcSmNeedInit;
            return NuwaNfcOk;
        }
        if (pkt->mt == NuwaNfcMtResponse) {
            if (pkt->gid != NuwaNfcGidCore || pkt->oid != NuwaNfcOidCoreReset)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            if (pkt->payload_len < 1)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            sm->nci_status = pkt->payload[0];
            if (sm->nci_status != 0)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrNciStatus);
            sm->reset_rsp_seen = 1;
            sm->state = sm->reset_ntf_seen ? NuwaNfcSmNeedInit : NuwaNfcSmWaitResetNtf;
            return NuwaNfcOk;
        }
        if (pkt->mt == NuwaNfcMtCommand)
            return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
        return NuwaNfcOk;
    }
    if (sm->state == NuwaNfcSmWaitResetNtf) {
        if (pkt->mt == NuwaNfcMtNotification && pkt->gid == NuwaNfcGidCore &&
            pkt->oid == NuwaNfcOidCoreReset) {
            const unsigned n = (unsigned)pkt->payload_len < (unsigned)sizeof sm->reset_ntf
                                   ? (unsigned)pkt->payload_len : (unsigned)sizeof sm->reset_ntf;
            for (unsigned i = 0; i < n; ++i)
                sm->reset_ntf[i] = pkt->payload[i];
            sm->reset_ntf_len = (uint8_t)n;
            sm->reset_ntf_seen = 1;
            sm->state = NuwaNfcSmNeedInit;
            return NuwaNfcOk;
        }
        if (pkt->mt == NuwaNfcMtResponse)
            return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
        return NuwaNfcOk;
    }
    if (sm->state == NuwaNfcSmWaitInitRsp) {
        if (pkt->mt == NuwaNfcMtResponse) {
            if (pkt->gid != NuwaNfcGidCore || pkt->oid != NuwaNfcOidCoreInit)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            if (pkt->payload_len < 1)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            sm->nci_status = pkt->payload[0];
            if (sm->nci_status != 0)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrNciStatus);
            sm->state = sm->mode == 2u ? NuwaNfcSmNeedDiscover : NuwaNfcSmDone;
            return NuwaNfcOk;
        }
        if (pkt->mt == NuwaNfcMtCommand)
            return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
        return NuwaNfcOk;
    }
    if (sm->state == NuwaNfcSmWaitDiscoverRsp) {
        if (pkt->mt == NuwaNfcMtResponse) {
            if (pkt->gid != NuwaNfcGidRf || pkt->oid != NuwaNfcOidRfDiscover)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            if (pkt->payload_len < 1)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
            sm->nci_status = pkt->payload[0];
            if (sm->nci_status != 0)
                return nuwa_nfc_sm_fail(sm, NuwaNfcErrNciStatus);
            sm->state = NuwaNfcSmDone;
            return NuwaNfcOk;
        }
        if (pkt->mt == NuwaNfcMtCommand)
            return nuwa_nfc_sm_fail(sm, NuwaNfcErrUnexpected);
        return NuwaNfcOk;
    }
    return NuwaNfcOk;
}

/* Returns 1 when a waiting state expired (state becomes Failed), 0 otherwise. */
static inline int nuwa_nfc_sm_tick(struct NuwaNfcSm *sm, uint64_t now_ms)
{
    if (!sm)
        return 0;
    if ((sm->state == NuwaNfcSmWaitResetRsp || sm->state == NuwaNfcSmWaitResetNtf ||
         sm->state == NuwaNfcSmWaitInitRsp || sm->state == NuwaNfcSmWaitDiscoverRsp) &&
        now_ms >= sm->deadline_ms) {
        ++sm->timeouts;
        nuwa_nfc_sm_fail(sm, NuwaNfcErrTimeout);
        return 1;
    }
    return 0;
}

/* Interrupt setup ordering/rollback state: share the TLMM summary line first,
 * then attach the exclusive SE engine IRQ. A failed share never leaves an SE
 * handler attached; a failed SE attach keeps tlmmShared so retry does not
 * re-share and cannot hit a permanent "already attached" error. */
enum NuwaNfcIrqStep {
    NuwaNfcIrqNone = 0,
    NuwaNfcIrqShareTlmm = 1,
    NuwaNfcIrqAttachSe = 2,
    NuwaNfcIrqReady = 3,
};

struct NuwaNfcIrqState {
    bool tlmmShared;
    bool seAttached;
};

static inline int nuwa_nfc_irq_next(const struct NuwaNfcIrqState *st)
{
    if (!st)
        return NuwaNfcIrqNone;
    if (!st->tlmmShared)
        return NuwaNfcIrqShareTlmm;
    if (!st->seAttached)
        return NuwaNfcIrqAttachSe;
    return NuwaNfcIrqReady;
}

static inline int nuwa_nfc_irq_step_done(struct NuwaNfcIrqState *st, int step, int rc)
{
    if (!st || rc != 0)
        return rc ? rc : NuwaNfcErrArg;
    if (step == NuwaNfcIrqShareTlmm) {
        st->tlmmShared = true;
        return NuwaNfcOk;
    }
    if (step == NuwaNfcIrqAttachSe) {
        st->seAttached = true;
        return NuwaNfcOk;
    }
    return NuwaNfcErrUnexpected;
}

/* Hardware setup rollback plan: restore pins and release private mappings only
 * while no SE handler is attached; keep shared GPLL0/QUP1 core-AHB votes, the
 * shared L15B rail vote and an already-registered TLMM share (including its
 * mapping, since the shared handler cannot be detached) so retries are
 * idempotent and never cut another driver's supply/clock. */
struct NuwaNfcRollbackPlan {
    bool restorePins;
    bool clearSe0Vote;
    bool unmapRegions;
    bool keepSharedVotes;
    bool keepRail;
    bool keepTlmmShare;
};

static inline int nuwa_nfc_rollback_plan(bool pinsConfigured, bool se0BitAdded, bool railVoted,
                                         bool tlmmShared, bool seAttached,
                                         struct NuwaNfcRollbackPlan *out)
{
    if (!out)
        return NuwaNfcErrArg;
    out->restorePins = pinsConfigured && !seAttached;
    out->clearSe0Vote = se0BitAdded && !seAttached;
    out->unmapRegions = !seAttached;
    out->keepSharedVotes = true;
    out->keepRail = railVoted;
    out->keepTlmmShare = tlmmShared;
    return NuwaNfcOk;
}

/* Saturating packed 16-bit counters for native_nfc_stats[15]: low half counts
 * sysctl writes, high half counts diagnostic runs and stays <= 0x7fff so the
 * signed int32 slot never overflows or goes negative. */
static inline uint32_t nuwa_nfc_packed_inc_low(uint32_t packed)
{
    uint32_t low = packed & 0xffffu;
    const uint32_t high = (packed >> 16) & 0x7fffu;
    if (low < 0xffffu)
        ++low;
    return (high << 16) | low;
}

static inline uint32_t nuwa_nfc_packed_inc_high(uint32_t packed)
{
    const uint32_t low = packed & 0xffffu;
    uint32_t high = (packed >> 16) & 0x7fffu;
    if (high < 0x7fffu)
        ++high;
    return (high << 16) | low;
}

#endif
