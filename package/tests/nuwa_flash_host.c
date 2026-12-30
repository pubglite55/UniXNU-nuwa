/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test suite for package/NuwaFlashCore.h (PM8550 4-channel dual-LED torch). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../NuwaFlashCore.h"

static unsigned g_checks = 0, g_fails = 0;
#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); g_fails++; } \
} while (0)

typedef struct {
    uint8_t regs[256];
    unsigned writes;
    unsigned fails_left;
    uint8_t fail_reg;
} MockFlash;

static int mock_read8(void *ctx, uint8_t reg, uint8_t *val) {
    MockFlash *m = (MockFlash *)ctx;
    if (m->fails_left && reg == m->fail_reg) { m->fails_left--; return -5; }
    *val = m->regs[reg];
    return 0;
}
static int mock_write8(void *ctx, uint8_t reg, uint8_t val) {
    MockFlash *m = (MockFlash *)ctx;
    if (m->fails_left && reg == m->fail_reg) { m->fails_left--; return -5; }
    m->regs[reg] = val;
    m->writes++;
    return 0;
}
static void mock_sleep_us(void *ctx, uint32_t us) { (void)ctx; (void)us; }

static void init_mock(MockFlash *m, nuwa_flash_dev_t *d) {
    memset(m, 0, sizeof(*m));
    m->regs[NUWA_FLASH_REG_REVISION] = NUWA_FLASH_REVISION_V0P1;
    m->regs[NUWA_FLASH_REG_TYPE] = NUWA_FLASH_TYPE_VAL;
    m->regs[NUWA_FLASH_REG_SUBTYPE] = NUWA_FLASH_SUBTYPE_4CH_VAL;
    /* Pretend channels 2/3 were preconfigured and must stay untouched. */
    m->regs[NUWA_FLASH_REG_IRESOLUTION] = 0xF0u;
    m->regs[NUWA_FLASH_REG_CHAN_EN] = 0x08u;
    m->regs[NUWA_FLASH_REG_ITARGET_BASE + 2] = 0x2Au;
    m->regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 3] = 0x05u;
    memset(d, 0, sizeof(*d));
    d->bus.read8 = mock_read8;
    d->bus.write8 = mock_write8;
    d->bus.sleep_us = mock_sleep_us;
    d->bus.ctx = m;
}

static void test_probe(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "valid 4CH flash probe succeeds");
    CHECK(d.initialized == 1 && d.revision == 1 && d.type == 0x18 && d.subtype == 0x07, "identity parsed");
    CHECK((m.regs[NUWA_FLASH_REG_TORCH_CLAMP] & 0x7f) == NUWA_FLASH_TORCH_CLAMP, "torch clamp programmed");
    CHECK(m.regs[NUWA_FLASH_REG_TORCH_CLAMP] == NUWA_FLASH_TORCH_CLAMP, "torch clamp bit7 untouched");
    CHECK(d.torch_on == 0, "torch starts off");

    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_TYPE] = 0x99;
    CHECK(nuwa_flash_probe_and_init(&d) == -19 && !d.initialized, "wrong type rejected");
    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_SUBTYPE] = 0x04;
    CHECK(nuwa_flash_probe_and_init(&d) == -19 && !d.initialized, "3CH subtype rejected");
    CHECK(nuwa_flash_probe_and_init(NULL) == -22, "null device rejected");
    CHECK(nuwa_flash_torch_set(&d, 100) == -19, "uninitialized torch set rejected");
}

static void test_torch_sequence(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe");
    unsigned before = m.writes;
    CHECK(nuwa_flash_torch_set(&d, 500) == 0, "torch 500mA on succeeds");
    CHECK(m.writes > before, "writes emitted");
    CHECK(m.regs[NUWA_FLASH_REG_MODULE_EN] == NUWA_FLASH_MODULE_EN_BIT, "MODULE_EN bit7 set");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x0C) == 0x08, "other channel enable bits preserved");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03) == 0x03, "both dual-LED channels enabled");
    CHECK((m.regs[NUWA_FLASH_REG_IRESOLUTION] & 0xF3) == 0xF3, "torch IRES 5mA on ch0/1, other bits preserved");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] == 49, "500mA / 2ch -> itarget code 49");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 1] == 49, "second channel itarget code 49");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 2] == 0x2Au, "unrelated channel itarget untouched");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 0] == 0 && m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 1] == 0, "torch timeout disabled");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 0] == 0x01 && m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 1] == 0x01, "SW strobe active");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 3] == 0x05, "unrelated strobe untouched");
    CHECK(d.torch_on == 1 && d.torch_ma == 500, "state tracks torch");

    CHECK(nuwa_flash_torch_set(&d, 999) == 0 && d.torch_ma == 500, "current clamped to 500mA");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] == 49, "clamped current encoded");
    CHECK(nuwa_flash_torch_set(&d, 250) == 0 && d.torch_ma == 250, "250mA accepted");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] == 24, "250mA / 2ch -> itarget code 24");

    CHECK(nuwa_flash_torch_off(&d) == 0, "torch off succeeds");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03) == 0, "torch channels disabled");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x08) == 0x08, "other channel enable preserved");
    CHECK(m.regs[NUWA_FLASH_REG_MODULE_EN] == NUWA_FLASH_MODULE_EN_BIT, "MODULE_EN kept while another channel enabled");
    CHECK(d.torch_on == 0 && d.torch_ma == 0, "state off");

    /* With channel 3 idle too, MODULE_EN must clear. */
    init_mock(&m, &d); m.regs[NUWA_FLASH_REG_CHAN_EN] = 0;
    CHECK(nuwa_flash_probe_and_init(&d) == 0 && nuwa_flash_torch_set(&d, 100) == 0, "torch on idle module");
    CHECK(nuwa_flash_torch_off(&d) == 0, "torch off idle module");
    CHECK(m.regs[NUWA_FLASH_REG_MODULE_EN] == 0, "MODULE_EN cleared when no channel remains");

    CHECK(nuwa_flash_torch_set(&d, 0) == 0 && d.torch_on == 0, "set 0 turns torch off");
}

static void test_faults_and_errors(void) {
    CHECK(nuwa_flash_itarget_code(500, 2, NUWA_FLASH_TORCH_IRES_UA) == 49, "itarget formula");
    CHECK(nuwa_flash_itarget_code(250, 2, NUWA_FLASH_TORCH_IRES_UA) == 24, "itarget mid");
    CHECK(nuwa_flash_itarget_code(0, 2, NUWA_FLASH_TORCH_IRES_UA) == 0, "itarget zero");
    CHECK(nuwa_flash_itarget_code(500, 0, 5000) == 0, "itarget zero channels");

    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe before bus error");
    m.fail_reg = NUWA_FLASH_REG_CHAN_EN; m.fails_left = 1;
    CHECK(nuwa_flash_torch_set(&d, 500) == -5 && d.last_rc == -5 && !d.torch_on, "bus error propagates and torch stays off");

    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_OTST1 | NUWA_FLASH_STS_VPH_LOW;
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe with fault status");
    CHECK(d.status2 == (NUWA_FLASH_STS_OTST1 | NUWA_FLASH_STS_VPH_LOW), "status2 captured");
    CHECK(nuwa_flash_torch_set(&d, 0) == 0, "torch off with fault status");
}

int main(void) {
    test_probe();
    test_torch_sequence();
    test_faults_and_errors();
    if (g_fails) {
        fprintf(stderr, "FAIL: %u/%u checks failed\n", g_fails, g_checks);
        return 1;
    }
    printf("PASS: nuwa_flash_host %u checks\n", g_checks);
    return 0;
}
