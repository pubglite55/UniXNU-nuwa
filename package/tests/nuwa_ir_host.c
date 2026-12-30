/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host unit tests for package/NuwaIrCore.h and its integration with drivers/QcomGeniSpi/GeniSpi.c.
 * Model tests only (no hardware). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../NuwaIrCore.h"
#include "GeniSpi.h"

static unsigned checks;

#define CHECK(x) do { \
    if (!(x)) { fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #x); exit(1); } \
    ++checks; \
} while (0)

static void test_board_and_clock_plan(void) {
    CHECK(NUWA_IR_SE_BASE == 0x00884000ULL && NUWA_IR_SE_SIZE == 0x4000ULL);
    CHECK(NUWA_IR_WRAPPER_BASE == 0x008c0000ULL && NUWA_IR_WRAPPER_SIZE == 0x2000ULL);
    CHECK(NUWA_IR_GIC_SPI == 583u && NUWA_IR_XNU_IRQ == 615u);
    CHECK(NUWA_IR_SRC_HZ == 19200000u);
    CHECK(NUWA_IR_GPIO_MOSI == 61u && NUWA_IR_GPIO_CLK == 62u && NUWA_IR_GPIO_CS == 63u);
    CHECK(NUWA_IR_GCC_WRAP2_VOTE_REG == 0x52010u && NUWA_IR_GCC_WRAP2_VOTE_BITS == 0x2fu);
    CHECK(NUWA_IR_GCC_WRAP2_S1_RCG == 0x1e148u);

    uint32_t speed = 0, div = 0, actual = 0;
    CHECK(nuwa_ir_clock_plan(19200000u, 38000u, 1u, &speed, &div, &actual) == 0);
    CHECK(speed == 608000u && div == 32u && actual == 37500u);   /* -1.3% vs 38 kHz */
    CHECK(nuwa_ir_clock_plan(19200000u, 40000u, 1u, &speed, &div, &actual) == 0);
    CHECK(speed == 640000u && div == 30u && actual == 40000u);
    CHECK(nuwa_ir_clock_plan(19200000u, 36000u, 1u, &speed, &div, &actual) == 0);
    CHECK(speed == 576000u && div == 34u && actual == 35294u);
    CHECK(nuwa_ir_clock_plan(100000000u, 38000u, 2u, &speed, &div, &actual) == 0);
    CHECK(speed == 608000u && div == 83u && actual == 37650u);
    CHECK(nuwa_ir_clock_plan(19200000u, 19999u, 1u, &speed, &div, &actual) == -1);
    CHECK(nuwa_ir_clock_plan(19200000u, 60001u, 1u, &speed, &div, &actual) == -1);
    CHECK(nuwa_ir_clock_plan(19200000u, 38000u, 3u, &speed, &div, &actual) == -1);
    CHECK(nuwa_ir_clock_plan(0u, 38000u, 1u, &speed, &div, &actual) == -1);
    CHECK(nuwa_ir_clock_plan(19200000u, 38000u, 1u, NULL, &div, &actual) == -1);
}

static void test_rcg_source_choice(void) {
    /* Parent map 0: 0=BI_TCXO 19.2 MHz, 1=GPLL0 main 600 MHz, 6=GPLL0 even 300 MHz. */
    CHECK(nuwa_ir_rcg_src_hz(0u) == 19200000u);
    CHECK(nuwa_ir_rcg_src_hz(1u << 8) == 600000000u);
    CHECK(nuwa_ir_rcg_src_hz(6u << 8) == 300000000u);
    CHECK(nuwa_ir_rcg_src_hz(2u << 8) == 0u && nuwa_ir_rcg_src_hz(7u << 8) == 0u);

    const uint32_t cfg100 = (1u << 8) | (2u << 12);   /* GPLL0 main / 6 = 100 MHz */
    const uint32_t cfg75 = (6u << 8) | (2u << 12);    /* GPLL0 even / 4 = 75 MHz */
    const uint32_t cfg300 = (6u << 8) | (2u << 12);   /* GPLL0 even / 1 = 300 MHz */
    const uint32_t cfg600 = (1u << 8) | (2u << 12);   /* GPLL0 main / 1 = 600 MHz */
    CHECK(nuwa_ir_rcg_hz(0u, 0u, 0u) == 19200000u);
    CHECK(nuwa_ir_rcg_hz(cfg100, 1u, 0xfffau) == 100000000u);
    CHECK(nuwa_ir_rcg_hz(cfg75, 1u, 0xfffcu) == 75000000u);
    CHECK(nuwa_ir_rcg_hz(cfg300, 1u, 0xffffu) == 300000000u);
    CHECK(nuwa_ir_rcg_hz(cfg600, 1u, 0xffffu) == 600000000u);
    CHECK(nuwa_ir_rcg_hz(2u << 8, 1u, 0xffffu) == 0u);

    nuwa_ir_rcg_level_t levels[NUWA_IR_DFS_LEVELS];
    memset(levels, 0, sizeof levels);
    levels[0].cfg = 0u; /* exact 19.2 MHz from BI_TCXO */
    levels[1].cfg = cfg100; levels[1].m = 1u; levels[1].n = 0xfffau;
    levels[2].cfg = cfg300; levels[2].m = 1u; levels[2].n = 0xffffu;
    levels[3].cfg = cfg600; levels[3].m = 1u; levels[3].n = 0xffffu;

    nuwa_ir_clock_source_t c;
    CHECK(nuwa_ir_choose_rcg_source(1u | (2u << 1), levels, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u,
                                    38000u, 1u, &c) == 0);
    CHECK(c.found == 1u && c.dfs == 1u && c.sel == 0u && c.active == 2u);
    CHECK(c.src_hz == 19200000u && c.divider == 32u && c.actual_carrier_hz == 37500u);

    /* Exact 19.2 MHz at a non-zero DFS level and oversampling 2. */
    nuwa_ir_rcg_level_t shifted[NUWA_IR_DFS_LEVELS];
    memset(shifted, 0, sizeof shifted);
    for (unsigned i = 0; i < NUWA_IR_DFS_LEVELS; ++i) shifted[i].cfg = 2u << 8;
    shifted[3].cfg = 0u;
    CHECK(nuwa_ir_choose_rcg_source(1u | (3u << 1), shifted, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u,
                                    38000u, 2u, &c) == 0);
    CHECK(c.dfs == 1u && c.sel == 3u && c.active == 3u && c.src_hz == 19200000u &&
          c.divider == 16u && c.actual_carrier_hz == 37500u);

    /* No 19.2 MHz level: fall back to the valid level with the closest carrier (600 MHz). */
    nuwa_ir_rcg_level_t fallback[NUWA_IR_DFS_LEVELS];
    memset(fallback, 0, sizeof fallback);
    for (unsigned i = 0; i < NUWA_IR_DFS_LEVELS; ++i) fallback[i].cfg = 2u << 8;
    fallback[1] = levels[1];
    fallback[2] = levels[2];
    fallback[3] = levels[3];
    CHECK(nuwa_ir_choose_rcg_source(1u, fallback, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u,
                                    38000u, 1u, &c) == 0);
    CHECK(c.dfs == 1u && c.sel == 3u && c.src_hz == 600000000u &&
          c.divider == 987u && c.actual_carrier_hz == 37993u);

    /* DFS disabled: use direct CFG/M/N at +4/+8/+0xc (not the stale DFS table). */
    CHECK(nuwa_ir_choose_rcg_source(0u, levels, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u,
                                    38000u, 1u, &c) == 0);
    CHECK(c.found == 1u && c.dfs == 0u && c.sel == 0u && c.active == 0u &&
          c.src_hz == 19200000u && c.divider == 32u && c.actual_carrier_hz == 37500u);
    CHECK(nuwa_ir_choose_rcg_source(0u, levels, NUWA_IR_DFS_LEVELS, cfg100, 1u, 0xfffau,
                                    38000u, 1u, &c) == 0);
    CHECK(c.dfs == 0u && c.sel == 0u && c.src_hz == 100000000u &&
          c.divider == 165u && c.actual_carrier_hz == 37878u);
    CHECK(nuwa_ir_choose_rcg_source(0u, levels, NUWA_IR_DFS_LEVELS, 2u << 8, 1u, 0xffffu,
                                    38000u, 1u, &c) == -1);

    /* Invalid arguments / no usable source. */
    nuwa_ir_rcg_level_t unknown[NUWA_IR_DFS_LEVELS];
    memset(unknown, 0, sizeof unknown);
    for (unsigned i = 0; i < NUWA_IR_DFS_LEVELS; ++i) unknown[i].cfg = 2u << 8;
    CHECK(nuwa_ir_choose_rcg_source(1u, unknown, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u, 38000u, 1u, &c) == -1);
    CHECK(nuwa_ir_choose_rcg_source(1u, NULL, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u, 38000u, 1u, &c) == -1);
    CHECK(nuwa_ir_choose_rcg_source(1u, levels, 0u, 0u, 0u, 0u, 38000u, 1u, &c) == -1);
    CHECK(nuwa_ir_choose_rcg_source(1u, levels, NUWA_IR_DFS_LEVELS + 1u, 0u, 0u, 0u, 38000u, 1u, &c) == -1);
    CHECK(nuwa_ir_choose_rcg_source(1u, levels, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u, 38000u, 1u, NULL) == -1);
    CHECK(nuwa_ir_choose_rcg_source(1u, levels, NUWA_IR_DFS_LEVELS, 0u, 0u, 0u, 19999u, 1u, &c) == -1);
}

static void test_carrier_words(void) {
    uint16_t pulse = 0, space = 1;
    CHECK(nuwa_ir_carrier_words(50u, &pulse, &space) == 0 && pulse == 0x00ffu && space == 0u);
    CHECK(nuwa_ir_carrier_words(25u, &pulse, &space) == 0 && pulse == 0x000fu && space == 0u);
    CHECK(nuwa_ir_carrier_words(1u, &pulse, &space) == 0 && pulse == 0x0001u && space == 0u);
    CHECK(nuwa_ir_carrier_words(75u, &pulse, &space) == 0 && pulse == 0x0fffu && space == 0u);
    CHECK(nuwa_ir_carrier_words(100u, &pulse, &space) == 0 && pulse == 0xffffu && space == 0u);
    CHECK(nuwa_ir_carrier_words(0u, &pulse, &space) == -1);
    CHECK(nuwa_ir_carrier_words(101u, &pulse, &space) == -1);
    CHECK(nuwa_ir_carrier_words(50u, NULL, &space) == -1);
}

static void test_nec_encoder(void) {
    CHECK(nuwa_ir_nec_code(0x04u, 0x08u) == 0xf708fb04u);
    CHECK(nuwa_ir_nec_code(0x00u, 0x00u) == 0xff00ff00u);
    CHECK(nuwa_ir_nec_code(0xffu, 0xffu) == 0x00ff00ffu);

    uint32_t pulses[NUWA_IR_NEC_DURATIONS];
    CHECK(nuwa_ir_nec_pulses(0x04u, 0x08u, pulses, NUWA_IR_NEC_DURATIONS) == 67);
    CHECK(pulses[0] == 9000u && pulses[1] == 4500u);
    const uint32_t code = nuwa_ir_nec_code(0x04u, 0x08u);
    for (unsigned bit = 0; bit < 32u; ++bit) {
        CHECK(pulses[2u + 2u * bit] == 560u);
        CHECK(pulses[3u + 2u * bit] == (((code >> bit) & 1u) ? 1690u : 560u));
    }
    CHECK(pulses[66] == 560u);
    CHECK(nuwa_ir_nec_pulses(0x04u, 0x08u, pulses, 66) == -1);
    CHECK(nuwa_ir_nec_pulses(0x04u, 0x08u, NULL, 67) == -1);

    uint32_t repeat[3];
    CHECK(nuwa_ir_nec_repeat_pulses(repeat, 3) == 3);
    CHECK(repeat[0] == 9000u && repeat[1] == 2250u && repeat[2] == 560u);
    CHECK(nuwa_ir_nec_repeat_pulses(repeat, 2) == -1);
}

static void test_encode_pulses(void) {
    uint16_t words[NUWA_IR_MAX_WORDS];
    nuwa_ir_encoded_t enc;
    const uint32_t raw[4] = {9000u, 4500u, 560u, 560u};
    const int n = nuwa_ir_encode_pulses(raw, 4, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc);
    CHECK(n == 555);   /* 342 + 171 + 21 + 21 */
    CHECK(enc.words == 555u && enc.bytes == 1110u && enc.carrier_hz == 38000u && enc.duty_percent == 50u);
    CHECK(enc.pulse_word == 0x00ffu && enc.space_word == 0u && enc.requested_us == 14620u);
    for (unsigned i = 0; i < 342u; ++i) CHECK(words[i] == 0x00ffu);
    for (unsigned i = 342u; i < 513u; ++i) CHECK(words[i] == 0x0000u);
    for (unsigned i = 513u; i < 534u; ++i) CHECK(words[i] == 0x00ffu);
    for (unsigned i = 534u; i < 555u; ++i) CHECK(words[i] == 0x0000u);

    /* Excess word count is rejected. */
    CHECK(nuwa_ir_encode_pulses(raw, 4, 38000u, 50u, words, 554u, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(raw, 4, 38000u, 50u, words, 555u, NULL) == 555);
    /* Invalid durations and zero-period inputs. */
    const uint32_t zero[1] = {0u};
    const uint32_t too_long[1] = {NUWA_IR_MAX_DURATION_US + 1u};
    const uint32_t tiny[1] = {1u};
    CHECK(nuwa_ir_encode_pulses(zero, 1, 38000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(too_long, 1, 38000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(tiny, 1, 20000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(NULL, 1, 38000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(raw, 0, 38000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(raw, 4, 10000u, 50u, words, NUWA_IR_MAX_WORDS, NULL) == -1);
    CHECK(nuwa_ir_encode_pulses(raw, 4, 38000u, 50u, NULL, NUWA_IR_MAX_WORDS, NULL) == -1);

    /* Little-endian byte packing matches Linux ir-spi's u16 tx buffer on arm64. */
    const uint16_t packed_words[3] = {0x00ffu, 0x0000u, 0x1234u};
    uint8_t bytes[8];
    CHECK(nuwa_ir_pack_bytes(packed_words, 3, bytes, sizeof bytes) == 6u);
    CHECK(bytes[0] == 0xffu && bytes[1] == 0x00u && bytes[2] == 0x00u && bytes[3] == 0x00u);
    CHECK(bytes[4] == 0x34u && bytes[5] == 0x12u);
    CHECK(nuwa_ir_pack_bytes(packed_words, 3, bytes, 5u) == 0u);
    CHECK(nuwa_ir_pack_bytes(packed_words, 0, bytes, sizeof bytes) == 0u);
}

static void test_parser(void) {
    nuwa_ir_request_t req;

    CHECK(nuwa_ir_parse_command("off", &req) == 0 && req.kind == NUWA_IR_KIND_OFF);
    CHECK(nuwa_ir_parse_command("  OFF  ", &req) == 0 && req.kind == NUWA_IR_KIND_OFF);
    CHECK(nuwa_ir_parse_command("off now", &req) == -1);
    CHECK(nuwa_ir_parse_command("", &req) == -1);
    CHECK(nuwa_ir_parse_command(NULL, &req) == -1);

    CHECK(nuwa_ir_parse_command("nec 0x04 0x08", &req) == 0 && req.kind == NUWA_IR_KIND_NEC &&
          req.address == 0x04u && req.command == 0x08u);
    CHECK(nuwa_ir_parse_command("NEC 4 8", &req) == 0 && req.address == 4u && req.command == 8u);
    CHECK(nuwa_ir_parse_command("nec 255 0", &req) == 0 && req.address == 255u && req.command == 0u);
    CHECK(nuwa_ir_parse_command("nec 256 0", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec 0 256", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec -1 0", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec 0x1ff 0", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec 1 2 3", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec", &req) == -1);
    CHECK(nuwa_ir_parse_command("nec 0xzz 0", &req) == -1);

    CHECK(nuwa_ir_parse_command("repeat", &req) == 0 && req.kind == NUWA_IR_KIND_REPEAT);
    CHECK(nuwa_ir_parse_command("repeat 1", &req) == -1);

    CHECK(nuwa_ir_parse_command("raw 9000 4500 560 560", &req) == 0 && req.kind == NUWA_IR_KIND_RAW &&
          req.raw_count == 4u && req.raw_us[0] == 9000u && req.raw_us[3] == 560u);
    CHECK(nuwa_ir_parse_command("raw 0x10 20", &req) == 0 && req.raw_count == 2u &&
          req.raw_us[0] == 16u && req.raw_us[1] == 20u);
    CHECK(nuwa_ir_parse_command("raw", &req) == -1);
    CHECK(nuwa_ir_parse_command("raw 0 10", &req) == -1);
    CHECK(nuwa_ir_parse_command("raw 10 abc", &req) == -1);
    CHECK(nuwa_ir_parse_command("raw 1000001", &req) == -1);

    CHECK(nuwa_ir_parse_command("burst 100000", &req) == 0 && req.kind == NUWA_IR_KIND_BURST &&
          req.burst_us == 100000u);
    CHECK(nuwa_ir_parse_command("burst 0", &req) == -1);
    CHECK(nuwa_ir_parse_command("burst 1000001", &req) == -1);
    CHECK(nuwa_ir_parse_command("burst", &req) == -1);
    CHECK(nuwa_ir_parse_command("burst 10 extra", &req) == -1);
    CHECK(nuwa_ir_parse_command("unknown", &req) == -1);

    /* 256 raw durations fit; the 257th is rejected. */
    char line[2048];
    size_t pos = 0;
    pos += (size_t)snprintf(line + pos, sizeof line - pos, "raw");
    for (unsigned i = 0; i < NUWA_IR_MAX_RAW; ++i) {
        pos += (size_t)snprintf(line + pos, sizeof line - pos, " 1000");
    }
    CHECK(nuwa_ir_parse_command(line, &req) == 0 && req.raw_count == NUWA_IR_MAX_RAW);
    pos += (size_t)snprintf(line + pos, sizeof line - pos, " 1000");
    CHECK(nuwa_ir_parse_command(line, &req) == -1);
}

static void test_build_request(void) {
    uint16_t words[NUWA_IR_MAX_WORDS];
    nuwa_ir_encoded_t enc;
    nuwa_ir_request_t req;

    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_OFF;
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 0 && enc.words == 0u);

    CHECK(nuwa_ir_parse_command("nec 0x04 0x08", &req) == 0);
    uint32_t pulses[NUWA_IR_NEC_DURATIONS];
    CHECK(nuwa_ir_nec_pulses(0x04u, 0x08u, pulses, NUWA_IR_NEC_DURATIONS) == 67);
    uint16_t direct[NUWA_IR_MAX_WORDS];
    nuwa_ir_encoded_t direct_enc;
    const int direct_n = nuwa_ir_encode_pulses(pulses, 67u, 38000u, 50u, direct, NUWA_IR_MAX_WORDS, &direct_enc);
    const int nec_n = nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc);
    CHECK(direct_n == 2566 && direct_n == nec_n);   /* 342+171 header + 16*(21+64) ones + 16*(21+21) zeros + 21 stop */
    CHECK(enc.words == (uint32_t)nec_n && enc.words == direct_enc.words && enc.requested_us == direct_enc.requested_us);
    CHECK(memcmp(words, direct, (size_t)nec_n * sizeof(uint16_t)) == 0);
    CHECK(words[0] == 0x00ffu && words[341] == 0x00ffu && words[342] == 0x0000u);
    CHECK(enc.bytes == enc.words * 2u);

    CHECK(nuwa_ir_parse_command("raw 9000 4500 560 560", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 555);
    CHECK(enc.words == 555u);

    CHECK(nuwa_ir_parse_command("repeat", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 449);   /* 342 + 86 + 21 */
    CHECK(enc.words == 449u);

    CHECK(nuwa_ir_parse_command("burst 100000", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 3800);
    CHECK(enc.words == 3800u && enc.bytes == 7600u && enc.requested_us == 100000u);
    for (unsigned i = 0; i < 3800u; ++i) CHECK(words[i] == 0x00ffu);
    CHECK(nuwa_ir_build_request(&req, 60000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);

    /* Word-cap boundaries: rejected requests are never clamped. */
    CHECK(nuwa_ir_parse_command("burst 200000", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);
    CHECK(nuwa_ir_parse_command("burst 102400", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 40000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 4096);
    CHECK(enc.words == 4096u && enc.bytes == 8192u);
    CHECK(nuwa_ir_parse_command("burst 102500", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 40000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);
    CHECK(nuwa_ir_parse_command("raw 100000 100000", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);

    nuwa_ir_request_clear(&req);
    req.kind = 99u;
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);
    CHECK(nuwa_ir_build_request(NULL, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);
}

static void test_request_limits(void) {
    nuwa_ir_request_t req;
    uint32_t words = 0u;
    nuwa_ir_request_clear(&req);

    CHECK(nuwa_ir_request_fits(NULL, 38000u, NUWA_IR_MAX_WORDS, &words) == -1);
    CHECK(nuwa_ir_request_words(NULL, 38000u, &words) == -1);
    CHECK(nuwa_ir_request_words(&req, 38000u, NULL) == -1);

    CHECK(nuwa_ir_parse_command("off", &req) == 0);
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 0u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 0u);

    CHECK(nuwa_ir_parse_command("nec 0x04 0x08", &req) == 0);
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 2566u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 2566u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, 2565u, &words) == -1 && words == 2566u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, NULL) == 0);
    CHECK(nuwa_ir_request_fits(&req, 38000u, 0u, &words) == -1);
    CHECK(nuwa_ir_request_words(&req, 19999u, &words) == -1);
    CHECK(nuwa_ir_request_words(&req, 60001u, &words) == -1);
    /* NEC always has 16 one-bits and 16 zero-bits; at 60 kHz it is 4092 words, just under the cap. */
    CHECK(nuwa_ir_request_words(&req, 60000u, &words) == 0 && words == 4092u);
    CHECK(nuwa_ir_request_fits(&req, 60000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 4092u);
    CHECK(nuwa_ir_request_fits(&req, 60000u, 4091u, &words) == -1 && words == 4092u);

    CHECK(nuwa_ir_parse_command("repeat", &req) == 0);
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 449u);
    CHECK(nuwa_ir_request_words(&req, 60000u, &words) == 0 && words == 709u);

    CHECK(nuwa_ir_parse_command("raw 9000 4500 560 560", &req) == 0);
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 555u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 555u);
    CHECK(nuwa_ir_parse_command("raw 100000 100000", &req) == 0);
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 7600u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 7600u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, NULL) == -1);

    /* Raw struct with 256 short durations fits (256 words); long ones exceed the cap. */
    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_RAW;
    req.raw_count = NUWA_IR_MAX_RAW;
    for (unsigned i = 0; i < NUWA_IR_MAX_RAW; ++i) req.raw_us[i] = 20u;   /* 0.76 -> 1 period each */
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 256u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == 0);
    for (unsigned i = 0; i < NUWA_IR_MAX_RAW; ++i) req.raw_us[i] = 100000u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == 0 && words == 256u * 3800u);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == -1);
    req.raw_count = 0u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);
    req.raw_count = NUWA_IR_MAX_RAW + 1u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);
    req.raw_count = 1u;
    req.raw_us[0] = 0u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);
    req.raw_us[0] = NUWA_IR_MAX_DURATION_US + 1u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);

    /* Burst cap checks matching the probe enqueue gate (sysctl/EINVAL, C API/-22). */
    CHECK(nuwa_ir_parse_command("burst 100000", &req) == 0);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 3800u);
    CHECK(nuwa_ir_request_fits(&req, 40000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 4000u);
    CHECK(nuwa_ir_request_fits(&req, 60000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 6000u);
    CHECK(nuwa_ir_parse_command("burst 200000", &req) == 0);
    CHECK(nuwa_ir_request_fits(&req, 38000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 7600u);
    CHECK(nuwa_ir_request_fits(&req, 20000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 4000u);
    CHECK(nuwa_ir_request_fits(&req, 21000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 4200u);
    CHECK(nuwa_ir_parse_command("burst 102400", &req) == 0);
    CHECK(nuwa_ir_request_fits(&req, 40000u, NUWA_IR_MAX_WORDS, &words) == 0 && words == 4096u);
    CHECK(nuwa_ir_parse_command("burst 102500", &req) == 0);
    CHECK(nuwa_ir_request_fits(&req, 40000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 4100u);
    CHECK(nuwa_ir_parse_command("burst 1000000", &req) == 0);
    CHECK(nuwa_ir_request_fits(&req, 20000u, NUWA_IR_MAX_WORDS, &words) == -1 && words == 20000u);

    nuwa_ir_request_clear(&req);
    req.kind = NUWA_IR_KIND_BURST;
    req.burst_us = 0u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);
    req.burst_us = NUWA_IR_MAX_DURATION_US + 1u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);
    nuwa_ir_request_clear(&req);
    req.kind = 99u;
    CHECK(nuwa_ir_request_words(&req, 38000u, &words) == -1);

    const uint32_t durations[2] = {1000u, 1000u};
    CHECK(nuwa_ir_durations_words(durations, 2u, 38000u, &words) == 0 && words == 76u);
    CHECK(nuwa_ir_durations_words(durations, 0u, 38000u, &words) == -1);
    CHECK(nuwa_ir_durations_words(NULL, 2u, 38000u, &words) == -1);
    CHECK(nuwa_ir_durations_words(durations, 2u, 38000u, NULL) == -1);
}

/* Minimal GENI SPI TX model: register file + 16-word TX FIFO that drains on each M_IRQ_STATUS read. */
#define SIM_DEPTH 16u
typedef struct {
    uint32_t reg[0x1000 / 4];
    uint32_t wrap_ver;
    uint32_t irq;
    uint32_t tx_wm;
    uint32_t txq[SIM_DEPTH + 4];
    unsigned txn;
    unsigned active;
    uint32_t cmd0;
    uint32_t tx_total, bytes_written;
    uint32_t wire[16384];
    unsigned fifo_peak, fifo_writes, status_reads;
    int error, wr_error;
} SpiSim;

static void sim_pump(SpiSim *m) {
    if (!m->active) return;
    if (m->error) {
        m->irq |= GENI_M_CMD_OVERRUN;
        return;
    }
    while (m->txn && m->bytes_written < m->tx_total) {
        uint32_t word = m->txq[0];
        for (unsigned i = 1; i < m->txn; ++i) m->txq[i - 1] = m->txq[i];
        --m->txn;
        for (unsigned k = 0; k < 4 && m->bytes_written < m->tx_total; ++k) {
            CHECK(m->bytes_written < sizeof m->wire / sizeof m->wire[0]);
            m->wire[m->bytes_written++] = (word >> (8 * k)) & 0xffu;
        }
    }
    if (m->bytes_written == m->tx_total) {
        m->irq |= GENI_M_CMD_DONE;
        m->active = 0;
    } else if (m->tx_wm) {
        m->irq |= GENI_M_TX_FIFO_WATERMARK;
    }
}

static uint32_t sim_rd(void *ctx, uint32_t r) {
    SpiSim *m = (SpiSim *)ctx;
    if (r == SE_GENI_M_IRQ_STATUS) {
        ++m->status_reads;
        sim_pump(m);
        return m->irq;
    }
    if (r == SE_GENI_RX_FIFO_STATUS) return 0u;
    if (r == SE_GENI_TX_FIFO_STATUS) return m->txn;
    CHECK(r < sizeof m->reg && !(r & 3u));
    return m->reg[r / 4];
}

static uint32_t sim_wrap_rd(void *ctx, uint32_t r) {
    SpiSim *m = (SpiSim *)ctx;
    CHECK(r == QUPV3_HW_VER_REG);
    return m->wrap_ver;
}

static void sim_wr(void *ctx, uint32_t r, uint32_t v) {
    SpiSim *m = (SpiSim *)ctx;
    CHECK(r < sizeof m->reg && !(r & 3u));
    switch (r) {
    case SE_GENI_M_IRQ_CLEAR:
        m->irq &= ~v;
        return;
    case SE_GENI_TX_WATERMARK_REG:
        m->reg[r / 4] = v;
        m->tx_wm = v;
        return;
    case SE_GENI_TX_FIFOn:
        ++m->fifo_writes;
        if (!m->active || (m->cmd0 >> GENI_M_OPCODE_SHIFT) != GENI_M_CMD_TX_ONLY) {
            m->irq |= GENI_M_ILLEGAL_CMD;
            return;
        }
        if (m->txn >= SIM_DEPTH) {
            m->wr_error = 1;
            m->irq |= GENI_M_TX_FIFO_WR_ERR;
            return;
        }
        m->txq[m->txn++] = v;
        if (m->txn > m->fifo_peak) m->fifo_peak = m->txn;
        return;
    case SE_GENI_M_CMD0: {
        m->cmd0 = v;
        if (m->active) {
            m->irq |= GENI_M_ILLEGAL_CMD | GENI_M_CMD_DONE;
            return;
        }
        CHECK((v >> GENI_M_OPCODE_SHIFT) == GENI_M_CMD_TX_ONLY);
        CHECK((v & GENI_M_PARAMS_MASK) == 0u);
        m->active = 1;
        m->tx_total = m->reg[SE_SPI_TX_TRANS_LEN / 4];
        m->bytes_written = 0;
        m->txn = 0;
        return;
    }
    case SE_GENI_M_CMD_CTRL_REG:
        if (v & GENI_M_CMD_CANCEL) { m->active = 0; m->irq |= GENI_M_CMD_CANCEL_DONE; }
        if (v & GENI_M_CMD_ABORT) { m->active = 0; m->irq |= GENI_M_CMD_ABORT_DONE; }
        return;
    default:
        m->reg[r / 4] = v;
        return;
    }
}

static void sim_init(SpiSim *m, int fifo_disabled) {
    memset(m, 0, sizeof *m);
    m->wrap_ver = 0x40010000u;
    m->reg[GENI_FW_REVISION_RO / 4] = (uint32_t)GENI_PROTO_SPI << GENI_FW_PROTO_SHIFT | 0x47u;
    m->reg[GENI_IF_DISABLE_RO / 4] = fifo_disabled ? GENI_FIFO_IF_DISABLE : 0u;
    m->reg[SE_HW_PARAM_0 / 4] = (32u << 24) | (SIM_DEPTH << 16);
}

static void test_geni_spi_integration(void) {
    SpiSim sim;
    struct geni_spi spi;
    struct geni_io se = {0}, wrapper = {0};
    uint16_t words[NUWA_IR_MAX_WORDS];
    nuwa_ir_encoded_t enc;
    nuwa_ir_request_t req;

    sim_init(&sim, 0);
    se = (struct geni_io){&sim, sim_rd, sim_wr, NULL};
    wrapper = (struct geni_io){&sim, sim_wrap_rd, NULL, NULL};
    memset(&spi, 0, sizeof spi);
    spi.se = se;
    spi.wrapper = wrapper;
    spi.poll_only = 1;
    spi.allow_fifo_disabled = 1;
    spi.poll_limit = 100000u;
    CHECK(geni_spi_init(&spi) == 0);
    CHECK(spi.info.protocol == GENI_PROTO_SPI && spi.info.tx_fifo_depth == SIM_DEPTH && spi.info.fifo_width_bits == 32u);
    CHECK(spi.oversampling == 1u && sim.reg[SE_IRQ_EN / 4] == 0u);   /* GIC SPI 583 output disabled */
    CHECK(sim.reg[SE_GENI_DMA_MODE_EN / 4] == 0u);                   /* FIFO PIO mode */
    CHECK(geni_spi_setup(&spi, 0u, 0u) == 0);

    uint32_t spi_speed = 0, divider = 0, actual = 0;
    CHECK(nuwa_ir_clock_plan(NUWA_IR_SRC_HZ, 38000u, spi.oversampling, &spi_speed, &divider, &actual) == 0);
    CHECK(spi_speed == 608000u && divider == 32u && actual == 37500u);
    CHECK(geni_spi_set_clock(&spi, spi_speed, NUWA_IR_SRC_HZ, 0u) == 0);
    CHECK(sim.reg[SE_GENI_CLK_SEL / 4] == 0u && sim.reg[GENI_SER_M_CLK_CFG / 4] == ((32u << GENI_CLK_DIV_SHIFT) | GENI_SER_CLK_EN));

    /* Full NEC frame through GeniSpi FIFO mode must match the encoder byte stream exactly. */
    CHECK(nuwa_ir_parse_command("nec 0x04 0x08", &req) == 0);
    const int nwords = nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc);
    CHECK(nwords == (int)enc.words && nwords == 2566);
    uint8_t bytes[NUWA_IR_MAX_BYTES];
    const uint32_t nbytes = nuwa_ir_pack_bytes(words, enc.words, bytes, sizeof bytes);
    CHECK(nbytes == (uint32_t)nwords * 2u && nbytes == 5132u);
    CHECK(geni_spi_transfer(&spi, bytes, NULL, nbytes, 0) == 0);
    CHECK(sim.bytes_written == nbytes && sim.fifo_peak <= SIM_DEPTH && !sim.wr_error);
    CHECK(sim.cmd0 >> GENI_M_OPCODE_SHIFT == GENI_M_CMD_TX_ONLY);
    CHECK(sim.reg[SE_SPI_TX_TRANS_LEN / 4] == nbytes);
    for (uint32_t i = 0; i < nbytes; ++i) CHECK(sim.wire[i] == bytes[i]);
    CHECK(sim.reg[SE_GENI_TX_PACKING_CFG0 / 4] == 522494u && sim.reg[SE_GENI_TX_PACKING_CFG1 / 4] == 1048318u);
    CHECK(sim.reg[SE_SPI_WORD_LEN / 4] == 4u && sim.reg[SE_GENI_BYTE_GRAN / 4] == 0u);
    CHECK(sim.reg[SE_GENI_TX_WATERMARK_REG / 4] == 0u && sim.irq == 0u);

    /* 100 ms 38 kHz burst (boot mode 3): 3800 words -> 7600 bytes, 7600 alternating 0xff/0x00 wire bits. */
    sim.bytes_written = 0;
    sim.status_reads = 0;
    sim.fifo_writes = 0;
    sim.fifo_peak = 0;
    CHECK(nuwa_ir_parse_command("burst 100000", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 38000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 3800);
    const uint32_t burst_bytes = nuwa_ir_pack_bytes(words, enc.words, bytes, sizeof bytes);
    CHECK(burst_bytes == 7600u && bytes[0] == 0xffu && bytes[1] == 0x00u && bytes[7599] == 0x00u);
    CHECK(geni_spi_transfer(&spi, bytes, NULL, burst_bytes, 0) == 0);
    CHECK(sim.bytes_written == burst_bytes && sim.fifo_peak <= SIM_DEPTH && sim.status_reads > 50u);
    for (uint32_t i = 0; i < burst_bytes; ++i) CHECK(sim.wire[i] == bytes[i]);

    /* Exact 4096-word cap (8192 bytes) at 40 kHz fits the TX buffer and the GENI FIFO model. */
    sim.bytes_written = 0;
    sim.fifo_peak = 0;
    CHECK(nuwa_ir_parse_command("burst 102400", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 40000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == 4096);
    const uint32_t max_bytes = nuwa_ir_pack_bytes(words, enc.words, bytes, sizeof bytes);
    CHECK(max_bytes == 8192u && bytes[0] == 0xffu && bytes[1] == 0x00u && bytes[8191] == 0x00u);
    CHECK(geni_spi_transfer(&spi, bytes, NULL, max_bytes, 0) == 0);
    CHECK(sim.bytes_written == max_bytes && sim.fifo_peak <= SIM_DEPTH && !sim.wr_error);
    for (uint32_t i = 0; i < max_bytes; ++i) CHECK(sim.wire[i] == bytes[i]);

    /* Over-cap burst at 40 kHz is rejected before packing/transfer. */
    CHECK(nuwa_ir_parse_command("burst 102500", &req) == 0);
    CHECK(nuwa_ir_build_request(&req, 40000u, 50u, words, NUWA_IR_MAX_WORDS, &enc) == -1);

    /* FIFO_IF_DISABLE set by firmware: allow_fifo_disabled still selects FIFO PIO (Linux fallback). */
    sim_init(&sim, 1);
    se = (struct geni_io){&sim, sim_rd, sim_wr, NULL};
    wrapper = (struct geni_io){&sim, sim_wrap_rd, NULL, NULL};
    memset(&spi, 0, sizeof spi);
    spi.se = se;
    spi.wrapper = wrapper;
    spi.poll_only = 1;
    spi.poll_limit = 100000u;
    CHECK(geni_spi_init(&spi) == GENI_ERR_NOTSUP);   /* still refuses unless explicitly allowed */
    spi.allow_fifo_disabled = 1;
    CHECK(geni_spi_init(&spi) == 0 && spi.info.fifo_disabled == 1);

    /* Engine error status propagates as GENI_ERR_IO. */
    sim_init(&sim, 0);
    se = (struct geni_io){&sim, sim_rd, sim_wr, NULL};
    wrapper = (struct geni_io){&sim, sim_wrap_rd, NULL, NULL};
    memset(&spi, 0, sizeof spi);
    spi.se = se;
    spi.wrapper = wrapper;
    spi.poll_only = 1;
    spi.poll_limit = 10000u;
    CHECK(geni_spi_init(&spi) == 0 && geni_spi_setup(&spi, 0u, 0u) == 0);
    CHECK(geni_spi_set_clock(&spi, 608000u, NUWA_IR_SRC_HZ, 0u) == 0);
    const uint8_t small[8] = {0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00};
    sim.error = 1;
    CHECK(geni_spi_transfer(&spi, small, NULL, sizeof small, 0) == GENI_ERR_IO);
}

int main(void) {
    test_board_and_clock_plan();
    test_rcg_source_choice();
    test_carrier_words();
    test_nec_encoder();
    test_encode_pulses();
    test_parser();
    test_build_request();
    test_request_limits();
    test_geni_spi_integration();
    printf("PASS: nuwa_ir_host %u checks\n", checks);
    return 0;
}
