/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Freestanding C11 encoder/parser core for the Xiaomi 13 Pro (nuwa, SM8550) IR blaster.
 *
 * Hardware facts (this header touches no registers; package/NuwaIrProbe.cpp owns the MMIO):
 *   - xiaomi-sm8550-common.dtsi: &qupv3_se9_spi { status = "ok"; ir-spi@0 {
 *       compatible = "ir-spi"; reg = <0>; spi-max-frequency = <19200000>; }; };
 *   - kalama-qupv3.dtsi: qupv3_se9_spi: spi@884000 (0x4000 bytes),
 *       interrupts = <GIC_SPI 583 IRQ_TYPE_LEVEL_HIGH>,
 *       clocks = <&gcc GCC_QUPV3_WRAP2_S1_CLK>;
 *     parent QUPv3_2 wrapper: qcom,qupv3_2_geni_se@8c0000 (0x2000 bytes).
 *   - kalama-pinctrl.dtsi: qupv3_se9_spi_{miso,mosi,clk,cs}_active on
 *       GPIO60..63 = qup2_se1_l0..l3, drive-strength <6>, bias-disable.
 *     pinctrl-sm8550.c lists qup2_se1 at function index 1 for GPIO60..63.
 *   - gcc-sm8550.c: QUPv3 wrap2 branch vote register 0x52010 bits 0 (core),
 *       1 (s_ahb), 2 (m_ahb), 3 (core_2x), 5 (s1); halt registers
 *       0x233d4 / 0x233d0 / 0x233cc / 0x23004 / 0x1e13c;
 *       gcc_qupv3_wrap2_s1_clk_src cmd_rcgr 0x1e148 (DFS, 16-bit MND, 5-bit HID,
 *       parents 0=BI_TCXO 19.2 MHz, 1=GPLL0 main 600 MHz, 6=GPLL0 even 300 MHz;
 *       its frequency table includes 19200000 Hz from BI_TCXO).
 *
 * Waveform encoding follows Linux drivers/media/rc/ir-spi.c (no code copied):
 *   - one carrier period is 16 SPI bits; request SPI speed = carrier_hz * 16.
 *   - on the SM8550 SE clock 19.2 MHz: 19.2 MHz / ceil(19.2e6 / (38000 * 16))
 *     = 19.2 MHz / 32 = 600 kHz, so actual carrier = 37.5 kHz (-1.3% vs 38 kHz).
 *   - duty cycle: bits = (duty_percent * 15) / 100; pulse word = GENMASK(bits, 0);
 *     space word = 0. At 50% duty pulse = 0x00ff, space = 0x0000.
 *   - words are written to the SPI byte stream little-endian (low byte first),
 *     matching Linux ir-spi's u16 tx_buf in memory on little-endian arm64; the
 *     GENI SPI engine packs 8-bit words MSB-first in each byte.
 *   - each duration_us becomes DIV_ROUND_CLOSEST(duration_us * carrier_hz, 1e6)
 *     consecutive carrier words; index 0/2/4... is a mark (pulse), 1/3/5... a space.
 */
#ifndef NUWA_IR_CORE_H
#define NUWA_IR_CORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Board facts from the nuwa SM8550 device tree and gcc-sm8550.c. */
#define NUWA_IR_SE_BASE 0x00884000ULL
#define NUWA_IR_SE_SIZE 0x4000ULL
#define NUWA_IR_WRAPPER_BASE 0x008c0000ULL
#define NUWA_IR_WRAPPER_SIZE 0x2000ULL
#define NUWA_IR_GIC_SPI 583u
#define NUWA_IR_XNU_IRQ (32u + NUWA_IR_GIC_SPI) /* GIC SPI 583 -> XNU vector 615 (masked: polled mode) */
#define NUWA_IR_SRC_HZ 19200000u
#define NUWA_IR_GCC_BASE 0x00100000ULL
#define NUWA_IR_TLMM_BASE 0x0f100000ULL
#define NUWA_IR_GPIO_MISO 60u
#define NUWA_IR_GPIO_MOSI 61u
#define NUWA_IR_GPIO_CLK 62u
#define NUWA_IR_GPIO_CS 63u
#define NUWA_IR_GCC_WRAP2_VOTE_REG 0x52010u
#define NUWA_IR_GCC_WRAP2_VOTE_BITS ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5))
#define NUWA_IR_GCC_WRAP2_S1_RCG 0x1e148u

/* Encoder limits and defaults. */
#define NUWA_IR_CARRIER_DEFAULT_HZ 38000u
#define NUWA_IR_CARRIER_MIN_HZ 20000u
#define NUWA_IR_CARRIER_MAX_HZ 60000u
#define NUWA_IR_DUTY_DEFAULT_PERCENT 50u
#define NUWA_IR_DUTY_MIN_PERCENT 1u
#define NUWA_IR_DUTY_MAX_PERCENT 100u
#define NUWA_IR_BITS_PER_CARRIER_PERIOD 16u
#define NUWA_IR_MAX_WORDS 4096u
#define NUWA_IR_MAX_BYTES (NUWA_IR_MAX_WORDS * 2u)
#define NUWA_IR_MAX_RAW 256u
#define NUWA_IR_CMD_MAX 1024u /* sysctl string buffer: at most 1023 chars + NUL */
#define NUWA_IR_MAX_DURATION_US 1000000u /* parser maximum; encoded words must fit NUWA_IR_MAX_WORDS */

/* Standard NEC timings (38 kHz timing reference; scaled by carrier_hz). */
#define NUWA_IR_NEC_HEADER_MARK_US 9000u
#define NUWA_IR_NEC_HEADER_SPACE_US 4500u
#define NUWA_IR_NEC_BIT_MARK_US 560u
#define NUWA_IR_NEC_ZERO_SPACE_US 560u
#define NUWA_IR_NEC_ONE_SPACE_US 1690u
#define NUWA_IR_NEC_REPEAT_SPACE_US 2250u
#define NUWA_IR_NEC_DURATIONS 67u

enum {
    NUWA_IR_KIND_OFF = 0,
    NUWA_IR_KIND_NEC = 1,
    NUWA_IR_KIND_RAW = 2,
    NUWA_IR_KIND_BURST = 3,
    NUWA_IR_KIND_REPEAT = 4
};

typedef struct {
    uint8_t kind;
    uint8_t address;
    uint8_t command;
    uint16_t raw_count;
    uint32_t raw_us[NUWA_IR_MAX_RAW];
    uint32_t burst_us;
} nuwa_ir_request_t;

typedef struct {
    uint32_t words;          /* carrier periods / 16-bit words */
    uint32_t bytes;          /* words * 2 */
    uint32_t carrier_hz;     /* requested carrier */
    uint32_t duty_percent;
    uint16_t pulse_word;
    uint16_t space_word;
    uint64_t requested_us;   /* sum of input durations before carrier rounding */
} nuwa_ir_encoded_t;

static inline void nuwa_ir_request_clear(nuwa_ir_request_t *req) {
    if (!req) return;
    req->kind = NUWA_IR_KIND_OFF;
    req->address = 0u;
    req->command = 0u;
    req->raw_count = 0u;
    req->burst_us = 0u;
}

static inline void nuwa_ir_encoded_clear(nuwa_ir_encoded_t *out) {
    if (!out) return;
    out->words = 0u;
    out->bytes = 0u;
    out->carrier_hz = 0u;
    out->duty_percent = 0u;
    out->pulse_word = 0u;
    out->space_word = 0u;
    out->requested_us = 0u;
}

static inline int nuwa_ir_token_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a++, cb = *b++;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
    }
    return *a == '\0' && *b == '\0';
}

static inline int nuwa_ir_next_token(const char **pp, char *tok, size_t cap) {
    if (!pp || !tok || cap < 2u) return -1;
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (*p == '\0') { *pp = p; return 0; }
    size_t n = 0u;
    while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (n + 1u >= cap) return -1;
        tok[n++] = *p++;
    }
    tok[n] = '\0';
    *pp = p;
    return 1;
}

static inline int nuwa_ir_parse_u32(const char *s, uint32_t *out) {
    if (!s || !*s || !out) return -1;
    uint32_t base = 10u;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16u;
        s += 2;
        if (!*s) return -1;
    }
    uint64_t value = 0u;
    while (*s) {
        uint32_t digit;
        if (*s >= '0' && *s <= '9') digit = (uint32_t)(*s - '0');
        else if (base == 16u && *s >= 'a' && *s <= 'f') digit = 10u + (uint32_t)(*s - 'a');
        else if (base == 16u && *s >= 'A' && *s <= 'F') digit = 10u + (uint32_t)(*s - 'A');
        else return -1;
        value = value * base + digit;
        if (value > 0xffffffffULL) return -1;
        ++s;
    }
    *out = (uint32_t)value;
    return 0;
}

/* Parse "off", "nec <addr> <cmd>", "repeat", "raw <us...>", "burst <us>".
 * Numbers are decimal or 0x hexadecimal. Returns 0 or -1. */
static inline int nuwa_ir_parse_command(const char *text, nuwa_ir_request_t *req) {
    if (!text || !req) return -1;
    nuwa_ir_request_clear(req);
    char tok[24];
    const char *p = text;
    int got = nuwa_ir_next_token(&p, tok, sizeof tok);
    if (got <= 0) return -1;
    if (nuwa_ir_token_eq(tok, "off")) {
        if (nuwa_ir_next_token(&p, tok, sizeof tok) != 0) return -1;
        req->kind = NUWA_IR_KIND_OFF;
        return 0;
    }
    if (nuwa_ir_token_eq(tok, "repeat")) {
        if (nuwa_ir_next_token(&p, tok, sizeof tok) != 0) return -1;
        req->kind = NUWA_IR_KIND_REPEAT;
        return 0;
    }
    if (nuwa_ir_token_eq(tok, "nec")) {
        uint32_t address = 0u, command = 0u;
        if (nuwa_ir_next_token(&p, tok, sizeof tok) <= 0 || nuwa_ir_parse_u32(tok, &address)) return -1;
        if (nuwa_ir_next_token(&p, tok, sizeof tok) <= 0 || nuwa_ir_parse_u32(tok, &command)) return -1;
        if (address > 0xffu || command > 0xffu) return -1;
        if (nuwa_ir_next_token(&p, tok, sizeof tok) != 0) return -1;
        req->kind = NUWA_IR_KIND_NEC;
        req->address = (uint8_t)address;
        req->command = (uint8_t)command;
        return 0;
    }
    if (nuwa_ir_token_eq(tok, "burst")) {
        uint32_t duration = 0u;
        if (nuwa_ir_next_token(&p, tok, sizeof tok) <= 0 || nuwa_ir_parse_u32(tok, &duration)) return -1;
        if (duration == 0u || duration > NUWA_IR_MAX_DURATION_US) return -1;
        if (nuwa_ir_next_token(&p, tok, sizeof tok) != 0) return -1;
        req->kind = NUWA_IR_KIND_BURST;
        req->burst_us = duration;
        return 0;
    }
    if (nuwa_ir_token_eq(tok, "raw")) {
        uint32_t count = 0u;
        for (;;) {
            got = nuwa_ir_next_token(&p, tok, sizeof tok);
            if (got == 0) break;
            if (got < 0) return -1;
            uint32_t duration = 0u;
            if (nuwa_ir_parse_u32(tok, &duration)) return -1;
            if (duration == 0u || duration > NUWA_IR_MAX_DURATION_US) return -1;
            if (count >= NUWA_IR_MAX_RAW) return -1;
            req->raw_us[count++] = duration;
        }
        if (count == 0u) return -1;
        req->kind = NUWA_IR_KIND_RAW;
        req->raw_count = (uint16_t)count;
        return 0;
    }
    return -1;
}

/* Linux ir-spi duty cycle: bits = duty * 15 / 100, pulse = GENMASK(bits, 0). */
static inline int nuwa_ir_carrier_words(uint32_t duty_percent, uint16_t *pulse_word, uint16_t *space_word) {
    if (!pulse_word || !space_word) return -1;
    if (duty_percent < NUWA_IR_DUTY_MIN_PERCENT || duty_percent > NUWA_IR_DUTY_MAX_PERCENT) return -1;
    const uint32_t bits = (duty_percent * 15u) / 100u;
    *pulse_word = (uint16_t)((1u << (bits + 1u)) - 1u);
    *space_word = 0u;
    return 0;
}

/* Divider plan matching drivers/QcomGeniSpi/GeniSpi.c geni_spi_set_clock():
 * div = ceil(sclk_hz / (oversampling * carrier_hz * 16)), actual = sclk / (oversampling * div * 16). */
static inline int nuwa_ir_clock_plan(uint32_t sclk_hz, uint32_t carrier_hz, uint32_t oversampling,
                                     uint32_t *spi_speed_hz, uint32_t *divider, uint32_t *actual_carrier_hz) {
    if (!spi_speed_hz || !divider || !actual_carrier_hz) return -1;
    if (sclk_hz == 0u || (oversampling != 1u && oversampling != 2u)) return -1;
    if (carrier_hz < NUWA_IR_CARRIER_MIN_HZ || carrier_hz > NUWA_IR_CARRIER_MAX_HZ) return -1;
    if (carrier_hz > 0xffffffffu / NUWA_IR_BITS_PER_CARRIER_PERIOD) return -1;
    const uint32_t speed = carrier_hz * NUWA_IR_BITS_PER_CARRIER_PERIOD;
    const uint64_t denom = (uint64_t)oversampling * speed;
    const uint64_t div = ((uint64_t)sclk_hz + denom - 1u) / denom;
    if (div == 0u || div > 0xfffu) return -1;
    *spi_speed_hz = speed;
    *divider = (uint32_t)div;
    *actual_carrier_hz = (uint32_t)((uint64_t)sclk_hz / ((uint64_t)oversampling * div * NUWA_IR_BITS_PER_CARRIER_PERIOD));
    return 0;
}

/* SM8550 QUP RCG clock source/DFS selection (matches package/TouchBoard.h
 * tb_src_hz()/tb_dfs_level_hz() and Linux clk-rcg2.c DFS register layout).
 * Parent map 0: 0=BI_TCXO 19.2 MHz, 1=GPLL0 main 600 MHz, 6=GPLL0 even 300 MHz.
 * CFG: src [10:8], mode [13:12], hid [4:0]; M/N are 16-bit, N stored as
 * (~N & 0xffff) + M. SE_CMD_DFSR bit 0 enables DFS; bits [4:1] are the active
 * level. When DFS is disabled the direct CFG/M/N registers (+4/+8/+0xc) apply. */
#define NUWA_IR_DFS_LEVELS 8u

typedef struct {
    uint32_t cfg;
    uint32_t m;
    uint32_t n;
} nuwa_ir_rcg_level_t;

typedef struct {
    uint8_t found;              /* 1 when a usable source/level was chosen */
    uint8_t dfs;                /* 1 DFS level, 0 direct RCG */
    uint8_t sel;                /* SE_GENI_CLK_SEL: DFS level or 0 direct */
    uint8_t active;             /* active DFS level from DFSR bits [3:1] */
    uint32_t cfg;
    uint32_t m;
    uint32_t n;
    uint32_t src_hz;
    uint32_t divider;
    uint32_t actual_carrier_hz;
} nuwa_ir_clock_source_t;

static inline uint32_t nuwa_ir_rcg_src_hz(uint32_t cfg) {
    const uint32_t src = (cfg >> 8) & 7u;
    return src == 0u ? 19200000u : src == 1u ? 600000000u : src == 6u ? 300000000u : 0u;
}

static inline uint64_t nuwa_ir_rcg_hz(uint32_t cfg, uint32_t mreg, uint32_t nreg) {
    uint64_t prate = nuwa_ir_rcg_src_hz(cfg);
    if (!prate) return 0u;
    const uint32_t mode = (cfg >> 12) & 3u;
    const uint32_t hid = cfg & 0x1fu;
    if (hid) {
        prate *= 2u;
        prate /= hid + 1u;
    }
    if (mode) {
        const uint32_t m = mreg & 0xffffu;
        const uint32_t n = ((~nreg) & 0xffffu) + m;
        if (n) {
            prate *= m;
            prate /= n;
        }
    }
    return prate;
}

/* Pick a usable RCG source for the IR carrier. Prefer an exact 19.2 MHz DFS
 * level (preserving the DTS spi-max-frequency / 37.5 kHz@38 kHz plan); if DFS
 * has no exact 19.2 MHz level, fall back to the valid level with the smallest
 * actual-carrier error. With DFS disabled, use the direct CFG/M/N source. */
static inline int nuwa_ir_choose_rcg_source(uint32_t dfsr_cmd,
                                            const nuwa_ir_rcg_level_t *levels, uint32_t level_count,
                                            uint32_t direct_cfg, uint32_t direct_m, uint32_t direct_n,
                                            uint32_t carrier_hz, uint32_t oversampling,
                                            nuwa_ir_clock_source_t *out) {
    if (!out) return -1;
    out->found = 0u; out->dfs = 0u; out->sel = 0u; out->active = (uint8_t)((dfsr_cmd >> 1) & 7u);
    out->cfg = 0u; out->m = 0u; out->n = 0u; out->src_hz = 0u; out->divider = 0u; out->actual_carrier_hz = 0u;
    if (dfsr_cmd & 1u) {
        if (!levels || level_count == 0u || level_count > NUWA_IR_DFS_LEVELS) return -1;
        uint64_t best_err = 0u;
        for (uint32_t l = 0u; l < level_count; ++l) {
            const uint64_t hz64 = nuwa_ir_rcg_hz(levels[l].cfg, levels[l].m, levels[l].n);
            if (!hz64 || hz64 > 0xffffffffULL) continue;
            const uint32_t hz = (uint32_t)hz64;
            uint32_t speed = 0u, div = 0u, actual = 0u;
            if (nuwa_ir_clock_plan(hz, carrier_hz, oversampling, &speed, &div, &actual)) continue;
            const uint64_t err = actual > carrier_hz ? (uint64_t)(actual - carrier_hz) : (uint64_t)(carrier_hz - actual);
            if (hz == NUWA_IR_SRC_HZ || !out->found || err < best_err) {
                if (hz != NUWA_IR_SRC_HZ) best_err = err;
                out->found = 1u; out->dfs = 1u; out->sel = (uint8_t)l;
                out->cfg = levels[l].cfg; out->m = levels[l].m; out->n = levels[l].n;
                out->src_hz = hz; out->divider = div; out->actual_carrier_hz = actual;
                if (hz == NUWA_IR_SRC_HZ) return 0;
            }
        }
        return out->found ? 0 : -1;
    }
    const uint64_t hz64 = nuwa_ir_rcg_hz(direct_cfg, direct_m, direct_n);
    if (!hz64 || hz64 > 0xffffffffULL) return -1;
    const uint32_t hz = (uint32_t)hz64;
    uint32_t speed = 0u, div = 0u, actual = 0u;
    if (nuwa_ir_clock_plan(hz, carrier_hz, oversampling, &speed, &div, &actual)) return -1;
    out->found = 1u; out->dfs = 0u; out->sel = 0u;
    out->cfg = direct_cfg; out->m = direct_m; out->n = direct_n;
    out->src_hz = hz; out->divider = div; out->actual_carrier_hz = actual;
    return 0;
}

/* Convert alternating mark/space microsecond durations into 16-bit carrier-period words.
 * Returns the word count (>= 1), or -1 on invalid input / overflow. */
static inline int nuwa_ir_encode_pulses(const uint32_t *durations_us, uint32_t count,
                                        uint32_t carrier_hz, uint32_t duty_percent,
                                        uint16_t *words, uint32_t max_words, nuwa_ir_encoded_t *out) {
    if (!durations_us || count == 0u || !words || max_words == 0u) return -1;
    if (carrier_hz < NUWA_IR_CARRIER_MIN_HZ || carrier_hz > NUWA_IR_CARRIER_MAX_HZ) return -1;
    uint16_t pulse = 0u, space = 0u;
    if (nuwa_ir_carrier_words(duty_percent, &pulse, &space)) return -1;
    uint32_t len = 0u;
    uint64_t total_us = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t us = durations_us[i];
        if (us == 0u || us > NUWA_IR_MAX_DURATION_US) return -1;
        total_us += us;
        const uint64_t periods = ((uint64_t)us * carrier_hz + 500000u) / 1000000u;
        if (periods > (uint64_t)(max_words - len)) return -1;
        const uint16_t word = (i & 1u) ? space : pulse;
        for (uint64_t k = 0u; k < periods; ++k) words[len++] = word;
    }
    if (len == 0u) return -1;
    if (out) {
        out->words = len;
        out->bytes = len * 2u;
        out->carrier_hz = carrier_hz;
        out->duty_percent = duty_percent;
        out->pulse_word = pulse;
        out->space_word = space;
        out->requested_us = total_us;
    }
    return (int)len;
}

/* Pack 16-bit SPI words low byte first (Linux ir-spi u16 buffer memory order on arm64).
 * Returns bytes written, or 0 on invalid/overflow. */
static inline uint32_t nuwa_ir_pack_bytes(const uint16_t *words, uint32_t count, uint8_t *bytes, uint32_t max_bytes) {
    if (!words || !bytes || count == 0u || count > max_bytes / 2u) return 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        bytes[2u * i] = (uint8_t)(words[i] & 0xffu);
        bytes[2u * i + 1u] = (uint8_t)(words[i] >> 8);
    }
    return count * 2u;
}

static inline uint32_t nuwa_ir_nec_code(uint8_t address, uint8_t command) {
    return (uint32_t)address | ((uint32_t)(uint8_t)(~address) << 8) |
           ((uint32_t)command << 16) | ((uint32_t)(uint8_t)(~command) << 24);
}

/* Build standard NEC durations: 9 ms mark, 4.5 ms space, 32 bits LSB-first
 * (address, ~address, command, ~command), each 560 us mark + 560/1690 us space,
 * trailing 560 us mark. Returns duration count (67) or -1. */
static inline int nuwa_ir_nec_pulses(uint8_t address, uint8_t command, uint32_t *durations_us, uint32_t max_count) {
    if (!durations_us || max_count < NUWA_IR_NEC_DURATIONS) return -1;
    const uint32_t code = nuwa_ir_nec_code(address, command);
    uint32_t n = 0u;
    durations_us[n++] = NUWA_IR_NEC_HEADER_MARK_US;
    durations_us[n++] = NUWA_IR_NEC_HEADER_SPACE_US;
    for (unsigned bit = 0u; bit < 32u; ++bit) {
        durations_us[n++] = NUWA_IR_NEC_BIT_MARK_US;
        durations_us[n++] = ((code >> bit) & 1u) ? NUWA_IR_NEC_ONE_SPACE_US : NUWA_IR_NEC_ZERO_SPACE_US;
    }
    durations_us[n++] = NUWA_IR_NEC_BIT_MARK_US;
    return (int)n;
}

static inline int nuwa_ir_nec_repeat_pulses(uint32_t *durations_us, uint32_t max_count) {
    if (!durations_us || max_count < 3u) return -1;
    durations_us[0] = NUWA_IR_NEC_HEADER_MARK_US;
    durations_us[1] = NUWA_IR_NEC_REPEAT_SPACE_US;
    durations_us[2] = NUWA_IR_NEC_BIT_MARK_US;
    return 3;
}

/* Exact encoded word count for alternating mark/space durations at carrier_hz,
 * without writing any words. Returns 0 and stores the count (>= 1), or -1. */
static inline int nuwa_ir_durations_words(const uint32_t *durations_us, uint32_t count,
                                          uint32_t carrier_hz, uint32_t *words_out) {
    if (!durations_us || count == 0u || !words_out) return -1;
    if (carrier_hz < NUWA_IR_CARRIER_MIN_HZ || carrier_hz > NUWA_IR_CARRIER_MAX_HZ) return -1;
    uint64_t total = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint32_t us = durations_us[i];
        if (us == 0u || us > NUWA_IR_MAX_DURATION_US) return -1;
        total += ((uint64_t)us * carrier_hz + 500000u) / 1000000u;
        if (total > 0xffffffffULL) return -1;
    }
    if (total == 0u) return -1;
    *words_out = (uint32_t)total;
    return 0;
}

/* Word count a request would encode to at carrier_hz (independent of duty cycle).
 * "off" yields 0 words. Returns 0 or -1 on invalid request/carrier. */
static inline int nuwa_ir_request_words(const nuwa_ir_request_t *req, uint32_t carrier_hz, uint32_t *words_out) {
    if (!req || !words_out) return -1;
    switch (req->kind) {
    case NUWA_IR_KIND_OFF:
        *words_out = 0u;
        return 0;
    case NUWA_IR_KIND_NEC: {
        uint32_t pulses[NUWA_IR_NEC_DURATIONS];
        const int n = nuwa_ir_nec_pulses(req->address, req->command, pulses, NUWA_IR_NEC_DURATIONS);
        if (n <= 0) return -1;
        return nuwa_ir_durations_words(pulses, (uint32_t)n, carrier_hz, words_out);
    }
    case NUWA_IR_KIND_REPEAT: {
        uint32_t pulses[3];
        const int n = nuwa_ir_nec_repeat_pulses(pulses, 3u);
        if (n <= 0) return -1;
        return nuwa_ir_durations_words(pulses, (uint32_t)n, carrier_hz, words_out);
    }
    case NUWA_IR_KIND_RAW:
        if (req->raw_count == 0u || req->raw_count > NUWA_IR_MAX_RAW) return -1;
        return nuwa_ir_durations_words(req->raw_us, (uint32_t)req->raw_count, carrier_hz, words_out);
    case NUWA_IR_KIND_BURST: {
        if (req->burst_us == 0u || req->burst_us > NUWA_IR_MAX_DURATION_US) return -1;
        const uint32_t one = req->burst_us;
        return nuwa_ir_durations_words(&one, 1u, carrier_hz, words_out);
    }
    default:
        return -1;
    }
}

/* Pre-enqueue / pre-transmit validation against the word cap at carrier_hz.
 * Returns 0 when the request fits in max_words, -1 when invalid or over the cap.
 * words_out (optional) receives the exact count even when it exceeds max_words. */
static inline int nuwa_ir_request_fits(const nuwa_ir_request_t *req, uint32_t carrier_hz,
                                       uint32_t max_words, uint32_t *words_out) {
    if (max_words == 0u) return -1;
    uint32_t words = 0u;
    if (nuwa_ir_request_words(req, carrier_hz, &words)) return -1;
    if (words_out) *words_out = words;
    return words <= max_words ? 0 : -1;
}

/* Build carrier words for a parsed request. Returns word count (0 for "off"), or -1. */
static inline int nuwa_ir_build_request(const nuwa_ir_request_t *req, uint32_t carrier_hz, uint32_t duty_percent,
                                        uint16_t *words, uint32_t max_words, nuwa_ir_encoded_t *out) {
    if (!req || !words || max_words == 0u) return -1;
    if (out) nuwa_ir_encoded_clear(out);
    switch (req->kind) {
    case NUWA_IR_KIND_OFF:
        return 0;
    case NUWA_IR_KIND_NEC: {
        uint32_t pulses[NUWA_IR_NEC_DURATIONS];
        const int n = nuwa_ir_nec_pulses(req->address, req->command, pulses, NUWA_IR_NEC_DURATIONS);
        if (n <= 0) return -1;
        return nuwa_ir_encode_pulses(pulses, (uint32_t)n, carrier_hz, duty_percent, words, max_words, out);
    }
    case NUWA_IR_KIND_REPEAT: {
        uint32_t pulses[3];
        const int n = nuwa_ir_nec_repeat_pulses(pulses, 3u);
        if (n <= 0) return -1;
        return nuwa_ir_encode_pulses(pulses, (uint32_t)n, carrier_hz, duty_percent, words, max_words, out);
    }
    case NUWA_IR_KIND_RAW:
        if (req->raw_count == 0u || req->raw_count > NUWA_IR_MAX_RAW) return -1;
        return nuwa_ir_encode_pulses(req->raw_us, (uint32_t)req->raw_count, carrier_hz, duty_percent,
                                     words, max_words, out);
    case NUWA_IR_KIND_BURST: {
        if (req->burst_us == 0u || req->burst_us > NUWA_IR_MAX_DURATION_US) return -1;
        const uint32_t one = req->burst_us;
        return nuwa_ir_encode_pulses(&one, 1u, carrier_hz, duty_percent, words, max_words, out);
    }
    default:
        return -1;
    }
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_IR_CORE_H */
