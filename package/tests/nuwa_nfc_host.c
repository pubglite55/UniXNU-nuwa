/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host tests of package/NuwaNfcCore.h (pure nuwa SN-NCI core). Model tests only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaNfcCore.h"

static unsigned checks;
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1);} ++checks;} while (0)

static void test_hardware_facts(void)
{
    CHECK(NUWA_NFC_I2C_ADDR == 0x28);
    CHECK(NUWA_NFC_SE_BASE == 0x00a80000ULL && NUWA_NFC_SE_SIZE == 0x4000);
    CHECK(NUWA_NFC_WRAPPER_BASE == 0x00ac0000ULL);
    CHECK(NUWA_NFC_GCC_RCG == 0x18010u);
    CHECK(NUWA_NFC_GCC_VOTE == 0x52008u && NUWA_NFC_GCC_GPLL0_ENABLE == 0x52018u);
    CHECK(NUWA_NFC_GCC_VOTE_BITS == 0x007c0000u);
    CHECK(NUWA_NFC_HALT_CORE_2X == 0x23294u && NUWA_NFC_HALT_CORE == 0x23284u &&
          NUWA_NFC_HALT_M_AHB == 0x2327cu && NUWA_NFC_HALT_S_AHB == 0x23280u &&
          NUWA_NFC_HALT_S0 == 0x18004u);
    CHECK(NUWA_NFC_GPIO_SDA == 28u && NUWA_NFC_GPIO_SCL == 29u &&
          NUWA_NFC_GPIO_VEN == 30u && NUWA_NFC_GPIO_FIRM == 12u &&
          NUWA_NFC_GPIO_CLKREQ == 31u && NUWA_NFC_GPIO_IRQ == 55u);
    CHECK(NUWA_NFC_PIN_CTL_I2C == 0x7u);
    CHECK(NUWA_NFC_PIN_CTL_OUTPUT == 0x200u);
    CHECK(NUWA_NFC_PIN_CTL_INPUT_PULLDOWN == 1u);
    CHECK(NUWA_NFC_PIN_CTL_INPUT_NOPULL == 0u);
    CHECK((NUWA_NFC_IRQ_CFG_BASE & 0x1ffu) == 0x76u);
    CHECK(NUWA_NFC_GIC_INTID == 385u && NUWA_NFC_TLMM_INTID == 240u);
    CHECK(NUWA_NFC_I2C_CLK_CFG_1M == 0x11u && NUWA_NFC_I2C_SCL_1M == 0x202012u);
    CHECK(strcmp(NUWA_NFC_RAIL_NAME, "ldob15") == 0 && NUWA_NFC_RAIL_MV == 1800u);
}

static void test_gate(void)
{
    struct NuwaNfcGateSignals s;
    memset(&s, 0, sizeof s);
    CHECK(nuwa_nfc_gate_decision(NULL) == kNuwaNfcGateDenyNoRequest);
    s.boardNuwa = true;
    s.hasSnNciAt0x28 = true;
    s.request = 1;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateAllow && nuwa_nfc_request_allowed(&s));
    s.request = 2;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateAllow && nuwa_nfc_request_allowed(&s));
    s.request = 0;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNoRequest && !nuwa_nfc_request_allowed(&s));
    s.request = 3;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNoRequest);
    s.request = 1;
    s.boardNuwa = false;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNotNuwa);
    s.boardNuwa = true;
    s.hasSnNciAt0x28 = false;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNoSnNci);
    s.hasSnNciAt0x28 = true;
    s.usbRetimerAllowed = true;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyUsbRetimerConflict);

    /* USB patch 0009 gate and the NFC gate must be mutually exclusive at 0x28. */
    struct NuwaUsbRetimerSignals usb;
    memset(&usb, 0, sizeof usb);
    usb.bootRetimer = -1;
    usb.boardNuwa = true;
    usb.hasNfcAt0x28 = true;
    CHECK(!nuwa_usb_retimer_allowed(&usb));
    s.boardNuwa = true;
    s.hasSnNciAt0x28 = true;
    s.usbRetimerAllowed = nuwa_usb_retimer_allowed(&usb);
    s.request = 1;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateAllow);
    memset(&usb, 0, sizeof usb);
    usb.bootRetimer = -1;
    CHECK(nuwa_usb_retimer_allowed(&usb)); /* legacy/PS5169 board */
    s.boardNuwa = false;
    s.hasSnNciAt0x28 = false;
    s.usbRetimerAllowed = nuwa_usb_retimer_allowed(&usb);
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNotNuwa);
    /* Even a mistaken boardNuwa claim cannot steal 0x28 while PS5169 is allowed. */
    s.boardNuwa = true;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNoSnNci);
    s.hasSnNciAt0x28 = true;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyUsbRetimerConflict);

    /* Stock nuwa ABL DTB has i2c@a80000 (qcom,geni-i2c) but no nq@28/sn-nci child.
     * The nuwa board + SE0 I2C node allow the NFC gate while the PS5169 retimer
     * remains denied; non-nuwa boards still require the explicit sn-nci node. */
    memset(&s, 0, sizeof s);
    s.boardNuwa = true;
    s.hasSe0I2c = true;
    s.request = 2;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateAllow && nuwa_nfc_request_allowed(&s));
    s.usbRetimerAllowed = true;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyUsbRetimerConflict);
    s.usbRetimerAllowed = false;
    s.boardNuwa = false;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNotNuwa);
    s.boardNuwa = true;
    s.hasSe0I2c = false;
    CHECK(nuwa_nfc_gate_decision(&s) == kNuwaNfcGateDenyNoSnNci);
}

struct FakeClock {
    uint32_t r[0x1000 / 4];
    uint32_t writes, drop, status_reads, forced_timing;
    int late_busy;
};

static uint32_t clock_read(void *ctx, uint32_t reg)
{
    struct FakeClock *f = ctx;
    CHECK(reg < sizeof f->r && !(reg & 3u));
    if (reg == NUWA_NFC_I2C_STATUS && ++f->status_reads > 1 && f->late_busy)
        return 1u;
    return f->r[reg / 4] | (reg == GENI_SCL_COUNTERS ? f->forced_timing : 0u);
}

static void clock_write(void *ctx, uint32_t reg, uint32_t value)
{
    struct FakeClock *f = ctx;
    CHECK(reg == NUWA_NFC_I2C_CLK_SEL || reg == GENI_CLK_CFG || reg == GENI_SCL_COUNTERS ||
          reg == 0x28u || reg == 0xe30u || reg == 0x24u || reg == 0x20u || reg == 0xe18u);
    ++f->writes;
    if (reg != f->drop)
        f->r[reg / 4] = value;
}

static void clock_reset(struct FakeClock *se, struct FakeClock *rcg)
{
    memset(se, 0, sizeof *se);
    memset(rcg, 0, sizeof *rcg);
    se->drop = UINT32_MAX;
    se->r[GENI_FW_REVISION / 4] = GENI_PROTO_I2C << 8;
    se->r[NUWA_NFC_I2C_CLK_SEL / 4] = 0x80u | 2u;
    se->r[GENI_CLK_CFG / 4] = 0x21u;
    se->r[GENI_SCL_COUNTERS / 4] = 0x502c16u; /* old nonzero config */
    rcg->r[TB_RCG_DFSR_CMD / 4] = 1u;
    for (unsigned i = 0; i < TB_DFS_LEVELS; ++i)
        rcg->r[TB_RCG_PERF_CFG(i) / 4] = (1u << 8) | 11u; /* 100 MHz */
    rcg->r[TB_RCG_PERF_CFG(5) / 4] = 1u; /* XO / 1 = 19.2 MHz */
}

static void test_clock(void)
{
    struct FakeClock se, rcg;
    const GeniIo sio = {clock_read, clock_write, &se};
    const GeniIo rio = {clock_read, NULL, &rcg};
    uint32_t d[16];

    CHECK(nuwa_nfc_i2c_clock(NULL, &rio, d) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_i2c_clock(&sio, NULL, d) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, NULL) == NuwaNfcErrArg);

    clock_reset(&se, &rcg);
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 0);
    CHECK(se.writes == 3 && rcg.writes == 0 && d[1] == 0x82u && d[3] == 0x502c16u);
    CHECK(d[5] == 5u && d[6] == 19200000u && d[7] == 0x85u);
    CHECK(d[8] == 0x11u && d[9] == 0x202012u);
    CHECK(d[10] == 0u && d[14] == 0u);

    /* Already-selected 19.2 MHz level is retained; old nonzero timing is repaired. */
    clock_reset(&se, &rcg);
    se.r[NUWA_NFC_I2C_CLK_SEL / 4] = 5u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 0 && d[5] == 5u && d[7] == 5u && se.writes == 3);

    /* Unsupported DFS level, protocol, FIFO-disable and busy engine do zero writes. */
    clock_reset(&se, &rcg);
    rcg.r[TB_RCG_PERF_CFG(5) / 4] = 0x701u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 3 && !se.writes);
    clock_reset(&se, &rcg);
    se.r[GENI_FW_REVISION / 4] = 2u << 8;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 1 && !se.writes);
    clock_reset(&se, &rcg);
    se.r[GENI_IF_DISABLE / 4] = 1u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 1 && !se.writes);
    for (unsigned bit = 0; bit <= 12; bit += 12) {
        clock_reset(&se, &rcg);
        se.r[NUWA_NFC_I2C_STATUS / 4] = 1u << bit;
        CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 2 && !se.writes);
    }
    clock_reset(&se, &rcg);
    se.late_busy = 1;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 2 && !se.writes);

    /* Readback mismatch and each write dropped fail with status 4. */
    const uint32_t regs[] = {NUWA_NFC_I2C_CLK_SEL, GENI_CLK_CFG, GENI_SCL_COUNTERS};
    for (unsigned i = 0; i < 3; ++i) {
        clock_reset(&se, &rcg);
        se.drop = regs[i];
        se.r[GENI_CLK_CFG / 4] = 0x31u;
        CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 4);
    }

    /* Reserved timing bits above the 30-bit field are ignored on readback. */
    clock_reset(&se, &rcg);
    se.forced_timing = 0xc0000000u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 0 && d[9] == 0xc0202012u);

    /* Cold engine setup when firmware left timing zero: five setup writes plus three. */
    clock_reset(&se, &rcg);
    se.r[GENI_CLK_CFG / 4] = 0u;
    se.r[GENI_SCL_COUNTERS / 4] = 0u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 0 && se.writes == 8);
    CHECK(se.r[0x20 / 4] == 1u && se.r[0x24 / 4] == 0x7fu);

    /* Non-DFS source must itself be 19.2 MHz; no table rewrite. */
    clock_reset(&se, &rcg);
    rcg.r[TB_RCG_DFSR_CMD / 4] = 0u;
    rcg.r[TB_RCG_CFG / 4] = 1u;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 0 && se.writes == 2 &&
          d[5] == UINT32_MAX && d[7] == 0x82u && d[8] == 0x11u);
    clock_reset(&se, &rcg);
    rcg.r[TB_RCG_DFSR_CMD / 4] = 0u;
    rcg.r[TB_RCG_CFG / 4] = 0x10bu;
    CHECK(nuwa_nfc_i2c_clock(&sio, &rio, d) == 3 && !se.writes);
}

struct GpioLog {
    unsigned gpios[16];
    int levels[16];
    unsigned delays[16];
    unsigned sets, delay_count;
};

static void gpio_set(void *ctx, unsigned gpio, int level)
{
    struct GpioLog *g = ctx;
    CHECK(g->sets < 16);
    g->gpios[g->sets] = gpio;
    g->levels[g->sets] = level;
    ++g->sets;
}

static void gpio_delay(void *ctx, unsigned ms)
{
    struct GpioLog *g = ctx;
    CHECK(g->delay_count < 16);
    g->delays[g->delay_count++] = ms;
}

static void test_gpio(void)
{
    struct GpioLog g;
    const struct NuwaNfcGpioOps ops = {gpio_set, gpio_delay};
    CHECK(nuwa_nfc_power_up(NULL, &g, false) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_power_down(NULL, &g) == NuwaNfcErrArg);

    memset(&g, 0, sizeof g);
    CHECK(nuwa_nfc_power_up(&ops, &g, false) == 0);
    CHECK(g.sets == 3 && g.delay_count == 2);
    CHECK(g.gpios[0] == NUWA_NFC_GPIO_VEN && g.levels[0] == 0);
    CHECK(g.gpios[1] == NUWA_NFC_GPIO_FIRM && g.levels[1] == 0);
    CHECK(g.delays[0] == 5 && g.gpios[2] == NUWA_NFC_GPIO_VEN && g.levels[2] == 1 && g.delays[1] == 20);

    memset(&g, 0, sizeof g);
    CHECK(nuwa_nfc_power_up(&ops, &g, true) == 0);
    CHECK(g.sets == 3 && g.gpios[1] == NUWA_NFC_GPIO_FIRM && g.levels[1] == 1);

    memset(&g, 0, sizeof g);
    CHECK(nuwa_nfc_power_down(&ops, &g) == 0);
    CHECK(g.sets == 2 && g.delay_count == 1);
    CHECK(g.gpios[0] == NUWA_NFC_GPIO_VEN && g.levels[0] == 0 &&
          g.gpios[1] == NUWA_NFC_GPIO_FIRM && g.levels[1] == 0 && g.delays[0] == 5);
}

static void test_nci_frames(void)
{
    uint8_t out[64];
    uint8_t small[2];
    const uint8_t payload[5] = {1, 2, 3, 4, 5};
    unsigned fragments = 0;

    CHECK(nuwa_nfc_build_core_reset(out, sizeof out) == 4);
    CHECK(memcmp(out, "\x20\x00\x01\x00", 4) == 0);
    CHECK(nuwa_nfc_build_core_init(out, sizeof out) == 3);
    CHECK(memcmp(out, "\x20\x01\x00", 3) == 0);
    CHECK(nuwa_nfc_build_rf_discover_nfc_a_poll(out, sizeof out) == 5);
    CHECK(memcmp(out, "\x21\x03\x02\x01\x00", 5) == 0);
    CHECK(nuwa_nfc_build_core_reset(small, sizeof small) == NuwaNfcErrCap);
    CHECK(nuwa_nfc_build_core_init(NULL, sizeof out) == NuwaNfcErrArg);

    CHECK(nuwa_nfc_fragment_packet(NuwaNfcMtCommand, NuwaNfcGidRf, NuwaNfcOidRfDiscover,
                                  payload, 5, 2, out, sizeof out, &fragments) == 14);
    CHECK(fragments == 3);
    const uint8_t expect[14] = {0x31, 3, 2, 1, 2, 0x31, 3, 2, 3, 4, 0x21, 3, 1, 5};
    CHECK(memcmp(out, expect, 14) == 0);
    CHECK(nuwa_nfc_fragment_packet(NuwaNfcMtCommand, NuwaNfcGidRf, 3, payload, 5, 2, small, sizeof small, &fragments) == NuwaNfcErrCap);
    CHECK(nuwa_nfc_fragment_packet(NuwaNfcMtCommand, 0, 0, NULL, 0, 255, out, sizeof out, &fragments) == 3);
    CHECK(fragments == 1 && out[0] == 0x20 && out[1] == 0 && out[2] == 0);
    CHECK(nuwa_nfc_fragment_packet(1, 0, 0, payload, 5, 0, out, sizeof out, 0) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_fragment_packet(1, 0, 0, NULL, 5, 2, out, sizeof out, 0) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_fragment_packet(1, 0, 0, payload, 5, 256, out, sizeof out, 0) == NuwaNfcErrArg);
}

static void test_nci_reassembly(void)
{
    struct NuwaNfcReassembler r;
    struct NuwaNfcPacket pkt;
    unsigned consumed = 0;
    const uint8_t single[] = {0x40, 0x00, 0x01, 0x00};
    nuwa_nfc_reasm_init(&r);
    for (unsigned i = 0; i < sizeof single; ++i) {
        const int got = nuwa_nfc_reasm_feed(&r, &single[i], 1, &consumed, &pkt);
        CHECK(consumed == 1);
        CHECK(got == (i + 1u == sizeof single ? NuwaNfcPacketReady : NuwaNfcNeedMore));
    }
    CHECK(pkt.mt == NuwaNfcMtResponse && pkt.gid == NuwaNfcGidCore && pkt.oid == 0 &&
          pkt.payload_len == 1 && pkt.payload[0] == 0 && !pkt.pbf);
    CHECK(r.rx_packets == 1 && r.rx_fragments == 1 && r.rx_errors == 0);

    /* Zero-payload notification is a complete 3-byte frame. */
    const uint8_t zero[] = {0x60, 0x00, 0x00};
    CHECK(nuwa_nfc_reasm_feed(&r, zero, sizeof zero, &consumed, &pkt) == NuwaNfcPacketReady);
    CHECK(consumed == 3 && pkt.mt == 3 && pkt.gid == 0 && pkt.oid == 0 && pkt.payload_len == 0);

    /* Fragmented notification: 5-byte payload split 2 + 3, fed byte by byte. */
    uint8_t wire[64];
    const uint8_t ntf[5] = {0xde, 0xad, 0xbe, 0xef, 0x7f};
    unsigned frags = 0;
    const int n = nuwa_nfc_fragment_packet(NuwaNfcMtNotification, NuwaNfcGidCore, 0,
                                           ntf, 5, 2, wire, sizeof wire, &frags);
    CHECK(n == 14 && frags == 3);
    nuwa_nfc_reasm_init(&r);
    int result = NuwaNfcNeedMore;
    for (unsigned i = 0; i < (unsigned)n; ++i) {
        result = nuwa_nfc_reasm_feed(&r, &wire[i], 1, &consumed, &pkt);
        CHECK(consumed == 1);
        if (i + 1u < (unsigned)n) CHECK(result == NuwaNfcNeedMore);
    }
    CHECK(result == NuwaNfcPacketReady && pkt.mt == 3 && pkt.gid == 0 && pkt.oid == 0);
    CHECK(pkt.payload_len == 5 && memcmp(pkt.payload, ntf, 5) == 0);
    CHECK(r.rx_packets == 1 && r.rx_fragments == 3 && r.rx_errors == 0);

    /* Whole wire buffer in one call consumes exactly the packet. */
    nuwa_nfc_reasm_init(&r);
    CHECK(nuwa_nfc_reasm_feed(&r, wire, (unsigned)n, &consumed, &pkt) == NuwaNfcPacketReady);
    CHECK(consumed == (unsigned)n && pkt.payload_len == 5);

    /* Two concatenated complete packets are delivered on consecutive calls. */
    uint8_t two[32];
    memcpy(two, wire, (size_t)n);
    memcpy(two + n, wire, (size_t)n);
    nuwa_nfc_reasm_init(&r);
    CHECK(nuwa_nfc_reasm_feed(&r, two, (unsigned)n * 2u, &consumed, &pkt) == NuwaNfcPacketReady);
    CHECK(consumed == (unsigned)n);
    unsigned consumed2 = 0;
    CHECK(nuwa_nfc_reasm_feed(&r, two + consumed, (unsigned)n * 2u - consumed, &consumed2, &pkt) == NuwaNfcPacketReady);
    CHECK(consumed2 == (unsigned)n && r.rx_packets == 2 && r.rx_fragments == 6);

    /* Continuation fragment with a different OID is rejected, then state recovers. */
    const uint8_t bad[] = {0x70, 0x00, 0x01, 0xaa, 0x60, 0x01, 0x01, 0xbb};
    nuwa_nfc_reasm_init(&r);
    CHECK(nuwa_nfc_reasm_feed(&r, bad, sizeof bad, &consumed, &pkt) == NuwaNfcErrFragMismatch);
    CHECK(consumed == sizeof bad && r.rx_errors == 1 && !r.assembling);
    CHECK(nuwa_nfc_reasm_feed(&r, single, sizeof single, &consumed, &pkt) == NuwaNfcPacketReady);

    /* Overflow past the 512-byte message cap is rejected on the third fragment. */
    uint8_t big[3 * 258];
    for (unsigned f = 0; f < 3; ++f) {
        big[f * 258] = (uint8_t)(0x70 | (f == 2 ? 0x00 : 0x00)); /* PBF on all three */
        big[f * 258 + 1] = 0x00;
        big[f * 258 + 2] = 255;
        memset(big + f * 258 + 3, (int)f, 255);
    }
    nuwa_nfc_reasm_init(&r);
    int big_result = NuwaNfcNeedMore;
    for (unsigned f = 0; f < 3; ++f) {
        unsigned c = 0;
        big_result = nuwa_nfc_reasm_feed(&r, big + f * 258, 258, &c, &pkt);
        if (f < 2) CHECK(big_result == NuwaNfcNeedMore && c == 258);
    }
    CHECK(big_result == NuwaNfcErrOverflow && r.rx_errors == 1 && !r.assembling);

    /* More than 64 fragments without completion is rejected. */
    uint8_t many[65 * 4];
    for (unsigned f = 0; f < 65; ++f) {
        many[f * 4] = 0x70;
        many[f * 4 + 1] = 0x00;
        many[f * 4 + 2] = 1;
        many[f * 4 + 3] = (uint8_t)f;
    }
    nuwa_nfc_reasm_init(&r);
    int many_result = NuwaNfcNeedMore;
    for (unsigned f = 0; f < 65; ++f) {
        unsigned c = 0;
        many_result = nuwa_nfc_reasm_feed(&r, many + f * 4, 4, &c, &pkt);
        if (f < 64) CHECK(many_result == NuwaNfcNeedMore && c == 4);
    }
    CHECK(many_result == NuwaNfcErrTooManyFragments && r.rx_errors == 1);

    /* Argument validation. */
    nuwa_nfc_reasm_init(&r);
    CHECK(nuwa_nfc_reasm_feed(NULL, single, 4, &consumed, &pkt) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_reasm_feed(&r, single, 4, NULL, &pkt) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_reasm_feed(&r, NULL, 0, &consumed, &pkt) == NuwaNfcNeedMore);
    CHECK(nuwa_nfc_reasm_feed(&r, single, 4, &consumed, NULL) == NuwaNfcErrArg);
}

static struct NuwaNfcPacket make_packet(uint8_t mt, uint8_t gid, uint8_t oid,
                                        const uint8_t *payload, unsigned len)
{
    struct NuwaNfcPacket p;
    memset(&p, 0, sizeof p);
    p.mt = mt;
    p.gid = gid;
    p.oid = oid;
    p.payload_len = (uint16_t)len;
    for (unsigned i = 0; i < len && i < NUWA_NFC_MAX_PACKET; ++i)
        p.payload[i] = payload[i];
    return p;
}

static void test_state_machine(void)
{
    struct NuwaNfcSm sm;
    uint8_t tx[32];
    unsigned len = 0;
    const uint8_t ok0[1] = {0};
    const uint8_t rsp_reset[] = {0x00};
    const uint8_t rsp_init[] = {0x00, 0x20, 0x00};
    const uint8_t rsp_disc[] = {0x00};
    const uint8_t ntf_reset[] = {0x00, 0x00, 0x00};

    CHECK(nuwa_nfc_sm_start(NULL, 1, 500) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_sm_start(&sm, 0, 500) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_sm_start(&sm, 3, 500) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_sm_start(&sm, 1, 0) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0 && sm.state == NuwaNfcSmNeedReset &&
          !nuwa_nfc_sm_terminal(&sm) && !nuwa_nfc_sm_done(&sm));

    /* Mode 1: RESET RSP -> RESET NTF -> INIT RSP -> DONE. */
    CHECK(nuwa_nfc_sm_next_tx(&sm, 1000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    CHECK(len == 4 && memcmp(tx, "\x20\x00\x01\x00", 4) == 0);
    CHECK(sm.state == NuwaNfcSmWaitResetRsp && sm.tx_frames == 1 && sm.deadline_ms == 1500);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 1001, tx, sizeof tx, &len) == NuwaNfcCmdNone && len == 0);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, rsp_reset, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmWaitResetNtf && sm.reset_rsp_seen);
    }
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtNotification, NuwaNfcGidCore, 0, ntf_reset, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmNeedInit && sm.reset_ntf_seen);
        CHECK(sm.reset_ntf_len == 3 && sm.reset_ntf[2] == 0);
    }
    CHECK(nuwa_nfc_sm_next_tx(&sm, 1100, tx, sizeof tx, &len) == NuwaNfcCmdInit);
    CHECK(len == 3 && memcmp(tx, "\x20\x01\x00", 3) == 0);
    CHECK(sm.state == NuwaNfcSmWaitInitRsp && sm.tx_frames == 2 && sm.deadline_ms == 1600);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 1, rsp_init, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmDone);
        CHECK(nuwa_nfc_sm_terminal(&sm) && nuwa_nfc_sm_done(&sm) && sm.error == 0);
        CHECK(nuwa_nfc_sm_next_tx(&sm, 1200, tx, sizeof tx, &len) == NuwaNfcCmdNone);
    }

    /* Reset NTF arriving before RSP also advances once RSP arrives. */
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 2000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtNotification, NuwaNfcGidCore, 0, ntf_reset, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmWaitResetRsp && sm.reset_ntf_seen);
    }
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, rsp_reset, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmNeedInit);
    }

    /* Mode 2: unrelated notifications are ignored; RF_DISCOVER RSP completes. */
    CHECK(nuwa_nfc_sm_start(&sm, 2, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 3000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, rsp_reset, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0);
        p = make_packet(NuwaNfcMtNotification, NuwaNfcGidCore, 0, ntf_reset, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0);
    }
    CHECK(nuwa_nfc_sm_next_tx(&sm, 3100, tx, sizeof tx, &len) == NuwaNfcCmdInit);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 1, rsp_init, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmNeedDiscover);
    }
    CHECK(nuwa_nfc_sm_next_tx(&sm, 3200, tx, sizeof tx, &len) == NuwaNfcCmdDiscover);
    CHECK(len == 5 && memcmp(tx, "\x21\x03\x02\x01\x00", 5) == 0);
    CHECK(sm.state == NuwaNfcSmWaitDiscoverRsp && sm.deadline_ms == 3700);
    {
        const uint8_t rf_ntf[] = {0x01, 0x02, 0x03};
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtNotification, NuwaNfcGidRf, 6, rf_ntf, 3);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && sm.state == NuwaNfcSmWaitDiscoverRsp);
    }
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidRf, 3, rsp_disc, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == 0 && nuwa_nfc_sm_done(&sm));
    }

    /* NCI error status fails with the status byte latched. */
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 4000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        const uint8_t bad_status[] = {0x03};
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, bad_status, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == NuwaNfcErrNciStatus);
        CHECK(sm.state == NuwaNfcSmFailed && sm.error == NuwaNfcErrNciStatus && sm.nci_status == 3);
        CHECK(!nuwa_nfc_sm_done(&sm) && nuwa_nfc_sm_tx_failed(&sm, NuwaNfcErrTransport) == NuwaNfcErrNciStatus);
    }

    /* Unexpected response and malformed short response fail. */
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 5000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 1, ok0, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == NuwaNfcErrUnexpected && sm.state == NuwaNfcSmFailed);
    }
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 5100, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        struct NuwaNfcPacket p = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, NULL, 0);
        CHECK(nuwa_nfc_sm_rx(&sm, &p) == NuwaNfcErrUnexpected && sm.state == NuwaNfcSmFailed);
    }

    /* Per-command timeout fails once the deadline is reached, not before. */
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 6000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    CHECK(nuwa_nfc_sm_tick(&sm, 6499) == 0 && sm.state == NuwaNfcSmWaitResetRsp);
    CHECK(nuwa_nfc_sm_tick(&sm, 6500) == 1 && sm.state == NuwaNfcSmFailed &&
          sm.error == NuwaNfcErrTimeout && sm.timeouts == 1);
    CHECK(nuwa_nfc_sm_tick(&sm, 7000) == 0);

    /* Transport failure marks failed; zero rc maps to transport error. */
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 7000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    CHECK(nuwa_nfc_sm_tx_failed(&sm, NuwaNfcErrTransport) == NuwaNfcErrTransport &&
          sm.state == NuwaNfcSmFailed);
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 7100, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    CHECK(nuwa_nfc_sm_tx_failed(&sm, 0) == NuwaNfcErrTransport && sm.state == NuwaNfcSmFailed);

    /* End-to-end fragmented reset notification through the reassembler. */
    struct NuwaNfcReassembler r;
    struct NuwaNfcPacket pkt;
    unsigned consumed = 0;
    uint8_t wire[64];
    unsigned frags = 0;
    const int wn = nuwa_nfc_fragment_packet(NuwaNfcMtNotification, NuwaNfcGidCore, 0,
                                            ntf_reset, 3, 1, wire, sizeof wire, &frags);
    CHECK(wn == 12 && frags == 3);
    nuwa_nfc_reasm_init(&r);
    CHECK(nuwa_nfc_sm_start(&sm, 1, 500) == 0);
    CHECK(nuwa_nfc_sm_next_tx(&sm, 8000, tx, sizeof tx, &len) == NuwaNfcCmdReset);
    {
        struct NuwaNfcPacket rsp = make_packet(NuwaNfcMtResponse, NuwaNfcGidCore, 0, rsp_reset, 1);
        CHECK(nuwa_nfc_sm_rx(&sm, &rsp) == 0 && sm.state == NuwaNfcSmWaitResetNtf);
    }
    CHECK(nuwa_nfc_reasm_feed(&r, wire, (unsigned)wn, &consumed, &pkt) == NuwaNfcPacketReady);
    CHECK(consumed == (unsigned)wn && pkt.mt == NuwaNfcMtNotification && pkt.payload_len == 3);
    CHECK(nuwa_nfc_sm_rx(&sm, &pkt) == 0 && sm.state == NuwaNfcSmNeedInit);
}

static void test_irq_state(void)
{
    struct NuwaNfcIrqState st = {false, false};
    CHECK(nuwa_nfc_irq_next(NULL) == NuwaNfcIrqNone);
    CHECK(nuwa_nfc_irq_next(&st) == NuwaNfcIrqShareTlmm);

    /* Failed share changes nothing; retry still asks for the shared TLMM line. */
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqShareTlmm, -5) == -5);
    CHECK(!st.tlmmShared && !st.seAttached);
    CHECK(nuwa_nfc_irq_next(&st) == NuwaNfcIrqShareTlmm);

    /* Share success advances to exclusive SE attach. */
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqShareTlmm, 0) == 0);
    CHECK(st.tlmmShared && !st.seAttached);
    CHECK(nuwa_nfc_irq_next(&st) == NuwaNfcIrqAttachSe);

    /* Failed SE attach preserves tlmmShared; retry must not re-share TLMM. */
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqAttachSe, 1) == 1);
    CHECK(st.tlmmShared && !st.seAttached);
    CHECK(nuwa_nfc_irq_next(&st) == NuwaNfcIrqAttachSe);

    /* SE attach success reaches Ready. */
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqAttachSe, 0) == 0);
    CHECK(st.tlmmShared && st.seAttached);
    CHECK(nuwa_nfc_irq_next(&st) == NuwaNfcIrqReady);

    /* Argument validation, repeat step and invalid step. */
    CHECK(nuwa_nfc_irq_step_done(NULL, NuwaNfcIrqShareTlmm, 0) == NuwaNfcErrArg);
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqShareTlmm, 0) == 0);
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqNone, 0) == NuwaNfcErrUnexpected);
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqReady, 0) == NuwaNfcErrUnexpected);
    CHECK(nuwa_nfc_irq_step_done(&st, NuwaNfcIrqAttachSe, 0) == 0);
}

static void test_rollback_plan(void)
{
    struct NuwaNfcRollbackPlan p;
    CHECK(nuwa_nfc_rollback_plan(false, false, false, false, false, NULL) == NuwaNfcErrArg);

    /* Fresh failure before any pin/clock/rail state: only unmap, keep nothing. */
    memset(&p, 0xff, sizeof p);
    CHECK(nuwa_nfc_rollback_plan(false, false, false, false, false, &p) == 0);
    CHECK(!p.restorePins && !p.clearSe0Vote && p.unmapRegions);
    CHECK(p.keepSharedVotes && !p.keepRail && !p.keepTlmmShare);

    /* Pins/SE0/rail all added, failure after bus setup before IRQ: restore
     * private state, retain shared GPLL0/QUP1 votes and the L15B rail vote. */
    CHECK(nuwa_nfc_rollback_plan(true, true, true, false, false, &p) == 0);
    CHECK(p.restorePins && p.clearSe0Vote && p.unmapRegions);
    CHECK(p.keepSharedVotes && p.keepRail && !p.keepTlmmShare);

    /* Share succeeded, SE attach failed: also retain the TLMM share. */
    CHECK(nuwa_nfc_rollback_plan(true, true, true, true, false, &p) == 0);
    CHECK(p.restorePins && p.clearSe0Vote && p.unmapRegions);
    CHECK(p.keepSharedVotes && p.keepRail && p.keepTlmmShare);

    /* If an SE handler is attached, never restore/unmap underneath it. */
    CHECK(nuwa_nfc_rollback_plan(true, true, true, true, true, &p) == 0);
    CHECK(!p.restorePins && !p.clearSe0Vote && !p.unmapRegions);
    CHECK(p.keepSharedVotes && p.keepRail && p.keepTlmmShare);
}

static void test_packed_counters(void)
{
    /* Low half (sysctl writes) saturates at 0xffff without spilling. */
    CHECK(nuwa_nfc_packed_inc_low(0u) == 1u);
    CHECK(nuwa_nfc_packed_inc_low(0x0000fffeu) == 0x0000ffffu);
    CHECK(nuwa_nfc_packed_inc_low(0x0000ffffu) == 0x0000ffffu);
    CHECK(nuwa_nfc_packed_inc_low(0x00010000u) == 0x00010001u);
    CHECK(nuwa_nfc_packed_inc_low(0x0001ffffu) == 0x0001ffffu);

    /* High half (diagnostic runs) saturates at 0x7fff so the signed int32
     * stats[15] slot can never go negative or overflow near INT32_MAX. */
    CHECK(nuwa_nfc_packed_inc_high(0u) == 0x00010000u);
    CHECK(nuwa_nfc_packed_inc_high(0x0000ffffu) == 0x0001ffffu);
    CHECK(nuwa_nfc_packed_inc_high(0x7ffeffffu) == 0x7fffffffu);
    CHECK(nuwa_nfc_packed_inc_high(0x7fffffffu) == 0x7fffffffu);
    CHECK(nuwa_nfc_packed_inc_low(0x7fffffffu) == 0x7fffffffu);
    CHECK(nuwa_nfc_packed_inc_low(0x7fff0000u) == 0x7fff0001u);
    /* Any stale high sign bit is masked out (never produces a negative slot). */
    CHECK(nuwa_nfc_packed_inc_low(0xffff0000u) == 0x7fff0001u);
    CHECK(nuwa_nfc_packed_inc_high(0xffffffffu) == 0x7fffffffu);
}

int main(void)
{
    test_hardware_facts();
    test_gate();
    test_clock();
    test_gpio();
    test_nci_frames();
    test_nci_reassembly();
    test_state_machine();
    test_irq_state();
    test_rollback_plan();
    test_packed_counters();
    printf("PASS nuwa nfc: %u checks\n", checks);
    return 0;
}
