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
    unsigned writes, delay_us, delay_while_on;
    unsigned fails_left;
    uint8_t fail_reg;
    unsigned inject_on_write_reg; /* 0 = disabled */
    uint8_t inject_reg;
    uint8_t inject_val;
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
    if (m->inject_on_write_reg && reg == m->inject_on_write_reg) {
        m->regs[m->inject_reg] = m->inject_val;
    }
    return 0;
}
static void mock_sleep_us(void *ctx, uint32_t us) {
    MockFlash *m = (MockFlash *)ctx;
    m->delay_us += us;
    m->delay_while_on |= m->regs[NUWA_FLASH_REG_CHAN_EN] & 3u;
}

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

static void test_boot_safety_shutdown(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    /* Simulate a lit torch left by a previous OS/bootloader, with channel 3 also enabled. */
    m.regs[NUWA_FLASH_REG_CHAN_EN] = 0x03u | 0x08u;
    m.regs[NUWA_FLASH_REG_MODULE_EN] = NUWA_FLASH_MODULE_EN_BIT;
    m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] = 0x80u | 49u;
    m.regs[NUWA_FLASH_REG_ITARGET_BASE + 1] = 49u;
    m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 0] = 0x85u;
    m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 1] = 0x85u;
    m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 0] = 0x00u;
    m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 1] = 0x00u;
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe with lit torch succeeds");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "boot-off clears torch channels");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x08u) == 0x08u, "boot-off preserves other channel enables");
    CHECK(m.regs[NUWA_FLASH_REG_MODULE_EN] == NUWA_FLASH_MODULE_EN_BIT, "MODULE_EN kept while other channel enabled");
    CHECK((m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] & 0x7fu) == 0u, "boot-off zeros ch0 ITARGET");
    CHECK((m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] & 0x80u) == 0x80u, "ITARGET bit7 preserved");
    CHECK((m.regs[NUWA_FLASH_REG_ITARGET_BASE + 1] & 0x7fu) == 0u, "boot-off zeros ch1 ITARGET");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 0] == 0u && m.regs[NUWA_FLASH_REG_CHAN_TIMER_BASE + 1] == 0u, "boot-off clears timers");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 0] == NUWA_FLASH_STROBE_SW_VAL &&
          m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 1] == NUWA_FLASH_STROBE_SW_VAL, "boot-off strobe idle");
    CHECK(m.regs[NUWA_FLASH_REG_CHAN_STROBE_BASE + 3] == 0x05u, "unrelated strobe untouched");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 2] == 0x2Au, "unrelated ITARGET untouched");
    CHECK(m.regs[NUWA_FLASH_REG_INT_LATCHED_CLR] == NUWA_FLASH_IRQ_ALL_MASK, "boot clears latched fault IRQ");
    CHECK(m.regs[NUWA_FLASH_REG_TORCH_CLAMP] == NUWA_FLASH_TORCH_CLAMP, "torch clamp programmed after boot-off");
    CHECK(d.torch_on == 0 && d.torch_ma == 0 && d.initialized == 1, "state clean after probe");

    /* No other channel enabled: MODULE_EN must be dropped too. */
    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_CHAN_EN] = 0x03u;
    m.regs[NUWA_FLASH_REG_MODULE_EN] = NUWA_FLASH_MODULE_EN_BIT;
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe idle module succeeds");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "idle boot-off clears channels");
    CHECK(m.regs[NUWA_FLASH_REG_MODULE_EN] == 0u, "idle boot-off clears MODULE_EN");

    /* Rejecting a non-flash peripheral must not touch any register. */
    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_TYPE] = 0x99u;
    CHECK(nuwa_flash_probe_and_init(&d) == -19 && !d.initialized && m.writes == 0, "wrong type rejected without writes");
    init_mock(&m, &d);
    m.regs[NUWA_FLASH_REG_SUBTYPE] = 0x04u;
    CHECK(nuwa_flash_probe_and_init(&d) == -19 && !d.initialized && m.writes == 0, "3CH subtype rejected without writes");
}

static void test_fault_gating_and_recovery(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe for fault tests");

    /* STATUS1 short-circuit on channel 0: torch refused (-5), hardware remains off. */
    m.regs[NUWA_FLASH_REG_STATUS1] = 0x01u;
    CHECK(nuwa_flash_torch_set(&d, 200) == -5, "short-circuit refuses torch with -5");
    CHECK(d.torch_on == 0 && d.last_rc == -5, "short-circuit state off and rc recorded");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "short-circuit leaves channels off");
    CHECK((d.fault_flags & NUWA_FLASH_FAULT_SHORT_CIRCUIT) != 0u, "SHORT_CIRCUIT decoded");
    m.regs[NUWA_FLASH_REG_STATUS1] = 0u;

    /* VPH low: refused (-11). */
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_VPH_LOW;
    CHECK(nuwa_flash_torch_set(&d, 200) == -11, "VPH low refuses torch with -11");
    CHECK(d.torch_on == 0 && (d.fault_flags & NUWA_FLASH_FAULT_VPH_LOW), "VPH_LOW decoded and off");
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;

    /* OTST1 over-temperature: conservative shutdown (-11), no invented derate value. */
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_OTST1;
    CHECK(nuwa_flash_torch_set(&d, 500) == -11, "OTST1 refuses torch with -11");
    CHECK(d.torch_on == 0 && (d.fault_flags & NUWA_FLASH_FAULT_OVER_TEMP), "OVER_TEMP decoded");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "OTST1 keeps channels off");
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;

    /* BOB thermal overload: hard fault (-5) with BOB_OVERLOAD and OVER_TEMP flags. */
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_BOB_THM_OVERLOAD;
    CHECK(nuwa_flash_torch_set(&d, 200) == -5, "BOB overload refuses torch with -5");
    CHECK(d.torch_on == 0 && (d.fault_flags & (NUWA_FLASH_FAULT_BOB_OVERLOAD | NUWA_FLASH_FAULT_OVER_TEMP)) ==
          (NUWA_FLASH_FAULT_BOB_OVERLOAD | NUWA_FLASH_FAULT_OVER_TEMP), "BOB overload flags decoded");
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;

    /* Over-current flag is reported but does not block (matches QcomPmicFlash). */
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_BCL_IBAT;
    CHECK(nuwa_flash_torch_set(&d, 100) == 0, "over-current flag alone does not block torch");
    CHECK(d.torch_on == 1 && d.torch_ma == 100, "torch on with over-current flag recorded");
    CHECK((d.fault_flags & NUWA_FLASH_FAULT_OVER_CURRENT) != 0u, "OVER_CURRENT decoded");
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;
    CHECK(nuwa_flash_torch_off(&d) == 0, "torch off before live fault test");

    /* Live torch: a blocking fault appearing on a re-set shuts hardware off. */
    CHECK(nuwa_flash_torch_set(&d, 300) == 0 && d.torch_on == 1, "torch on before live fault");
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_VPH_LOW;
    CHECK(nuwa_flash_torch_set(&d, 300) == -11, "live VPH fault aborts active torch");
    CHECK(d.torch_on == 0 && (m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "live fault forces channels off");

    /* Watchdog helper: status-only check shuts an active torch off and updates state. */
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;
    CHECK(nuwa_flash_torch_set(&d, 250) == 0 && d.torch_on == 1, "torch on for watchdog test");
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_OTST2;
    CHECK(nuwa_flash_torch_monitor(&d) == -11, "monitor aborts torch on OTST2");
    CHECK(d.torch_on == 0 && d.torch_ma == 0 && d.last_rc == -11, "monitor state off");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "monitor clears channels");
    CHECK(nuwa_flash_torch_monitor(&d) == 0, "monitor no-op when torch off");

    /* Recovery: STATUS3 timeout decode + INT_LATCHED_CLR path, then torch succeeds again. */
    m.regs[NUWA_FLASH_REG_STATUS2] = 0u;
    m.regs[NUWA_FLASH_REG_STATUS3] = 0x04u; /* channel 1 safety timer bit */
    m.regs[NUWA_FLASH_REG_INT_RT_STS] = NUWA_FLASH_IRQ_FAULT_BIT;
    CHECK(nuwa_flash_read_status(&d) == 0, "status read for timeout test");
    CHECK((d.fault_flags & NUWA_FLASH_FAULT_TIMEOUT) != 0u, "STATUS3 timeout decoded");
    CHECK((d.fault_flags & NUWA_FLASH_FAULT_IRQ_LATCHED) != 0u, "IRQ fault bit decoded");
    m.regs[NUWA_FLASH_REG_STATUS3] = 0u;
    m.regs[NUWA_FLASH_REG_INT_RT_STS] = 0u;
    CHECK(nuwa_flash_clear_faults(&d) == 0, "clear_faults succeeds");
    CHECK(m.regs[NUWA_FLASH_REG_INT_LATCHED_CLR] == NUWA_FLASH_IRQ_ALL_MASK, "INT_LATCHED_CLR written");
    CHECK(d.fault_flags == NUWA_FLASH_FAULT_NONE, "fault flags cleared");
    CHECK(nuwa_flash_torch_set(&d, 250) == 0 && d.torch_on == 1 && d.torch_ma == 250, "torch recovers after clear_faults");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] == 24, "recovered current encoded");
    CHECK(nuwa_flash_torch_off(&d) == 0 && d.torch_on == 0, "torch off after recovery");
}

static void test_failure_recovery_and_idempotence(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe for error recovery");

    /* Bus fault mid-sequence after the disable step: cleanup runs, state stays honest. */
    m.fail_reg = NUWA_FLASH_REG_CHAN_TIMER_BASE;
    m.fails_left = 1;
    unsigned before = m.writes;
    CHECK(nuwa_flash_torch_set(&d, 500) == -5, "timer write bus error returns -5");
    CHECK(m.writes > before, "failure path issued cleanup writes");
    CHECK(d.torch_on == 0 && d.last_rc == -5, "failed set leaves torch state off with rc");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "failed set leaves channels off");
    CHECK((m.regs[NUWA_FLASH_REG_ITARGET_BASE + 0] & 0x7fu) == 0u, "failed set cleans ITARGET");
    CHECK(d.torch_ma == 0, "failed set clears reported current");

    /* Fault asserted during the enable sequence is caught by the post-enable status read. */
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe before post-enable fault");
    m.inject_on_write_reg = NUWA_FLASH_REG_CHAN_STROBE_BASE + 1u;
    m.inject_reg = NUWA_FLASH_REG_STATUS2;
    m.inject_val = NUWA_FLASH_STS_VPH_LOW;
    CHECK(nuwa_flash_torch_set(&d, 200) == -11, "post-enable VPH fault aborts torch");
    CHECK(d.torch_on == 0 && (m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "post-enable fault leaves hardware off");
    m.inject_on_write_reg = 0u;

    /* Overflow clamp and repeated on/off calls are idempotent. */
    init_mock(&m, &d);
    CHECK(nuwa_flash_probe_and_init(&d) == 0, "probe for clamp/idempotence");
    CHECK(nuwa_flash_torch_set(&d, 0xffffffffu) == 0 && d.torch_ma == 500, "UINT32_MAX clamps to 500mA");
    CHECK(m.regs[NUWA_FLASH_REG_ITARGET_BASE + 1] == 49, "clamped ch1 code 49");
    CHECK(nuwa_flash_torch_set(&d, 500) == 0 && d.torch_ma == 500, "repeated same-level set succeeds");
    CHECK(nuwa_flash_torch_off(&d) == 0 && nuwa_flash_torch_off(&d) == 0, "repeated off is idempotent");
    CHECK((m.regs[NUWA_FLASH_REG_CHAN_EN] & 0x03u) == 0u, "idle after repeated off");
    CHECK(nuwa_flash_torch_set(&d, 0) == 0 && d.torch_on == 0, "set(0) on idle torch stays off");

    /* Probe bus error propagates and leaves initialized clear; API null guards hold. */
    init_mock(&m, &d);
    m.fail_reg = NUWA_FLASH_REG_TYPE;
    m.fails_left = 1;
    CHECK(nuwa_flash_probe_and_init(&d) == -5 && !d.initialized, "probe read error propagates");
    CHECK(nuwa_flash_shutdown(NULL) == -22, "shutdown null rejected");
    CHECK(nuwa_flash_clear_faults(NULL) == -22, "clear_faults null rejected");
    CHECK(nuwa_flash_torch_monitor(NULL) == -22, "monitor null rejected");
    CHECK(nuwa_flash_decode_faults(0u, 0u, 0u, 0u) == NUWA_FLASH_FAULT_NONE, "empty status has no faults");
}

static void test_strobe(void) {
    MockFlash m; nuwa_flash_dev_t d;
    init_mock(&m, &d);
    CHECK(nuwa_flash_encode_timer_ms(0) == 0x93, "default timer");
    CHECK(nuwa_flash_encode_timer_ms(200) == 0x93, "200 ms");
    CHECK(nuwa_flash_encode_timer_ms(10) == 0x80, "10 ms");
    CHECK(nuwa_flash_encode_timer_ms(1280) == 0xff, "1280 ms");
    CHECK(nuwa_flash_encode_timer_ms(UINT32_MAX) == 0xff, "saturate before rounding");
    CHECK(nuwa_flash_strobe_begin(&d, 500, 10) == -19, "no unprobed flash");
    CHECK(!nuwa_flash_probe_and_init(&d), "strobe probe");
    CHECK(nuwa_flash_strobe_begin(&d, 1501, 10) == -22, "overcurrent");
    CHECK(nuwa_flash_strobe_begin(&d, 500, 1281) == -22, "overlong");
    CHECK(!nuwa_flash_torch_set(&d, 300), "preemptible torch");
    m.regs[0x65] = 0xa0;
    CHECK(!nuwa_flash_strobe_begin(&d, 1500, 0), "flash preempt");
    CHECK(d.strobe_on && !d.torch_on && d.resume_ma == 300 && d.strobe_ma == 1500, "pulse state");
    CHECK(m.regs[0x3e] == 0x93 && m.regs[0x3f] == 0x93 && d.strobe_duration_ms == 200, "dual timer");
    CHECK(m.regs[0x42] == 59 && m.regs[0x43] == 59 && !(m.regs[0x49] & 3), "flash resolution");
    CHECK(m.regs[0x65] == 0xa1 && m.delay_us == 500 && !m.delay_while_on, "LMH before enable");
    CHECK(nuwa_flash_torch_set(&d, 200) == -16 && nuwa_flash_strobe_begin(&d, 250, 10) == -16, "no rearm");
    CHECK(!nuwa_flash_strobe_complete(&d, 1) && d.torch_ma == 300 && !d.strobe_on, "restore");
    CHECK(m.regs[0x65] == 0xa0 && !m.regs[0x3e] && !m.regs[0x3f], "release owned LMH and timers");
    CHECK(!nuwa_flash_strobe_begin(&d, 500, 20) && m.delay_us == 500, "low pulse");
    m.regs[NUWA_FLASH_REG_STATUS2] = NUWA_FLASH_STS_OTST1;
    CHECK(nuwa_flash_strobe_complete(&d, 1) < 0 && !d.strobe_on && !d.torch_on && !d.resume_ma, "fault never restores");
    m.regs[NUWA_FLASH_REG_STATUS2] = 0;
    CHECK(!nuwa_flash_strobe_begin(&d, 1000, 10) && m.delay_us == 1000, "LMH threshold");
    m.fail_reg = NUWA_FLASH_REG_CHAN_EN; m.fails_left = 1;
    CHECK(nuwa_flash_shutdown(&d) < 0 && d.off_pending && m.regs[0x3e] == 0x80, "failed off retains safety timer");
    CHECK(!nuwa_flash_strobe_monitor(&d) && !d.off_pending && !d.strobe_on && m.regs[0x65] == 0xa0, "retry off");
    m.regs[0x65] = 0xa1;
    CHECK(!nuwa_flash_strobe_begin(&d, 1000, 30) && !nuwa_flash_shutdown(&d) && m.regs[0x65] == 0xa1, "shared LMH");
    CHECK(m.regs[0x4e] == 8 && m.regs[0x44] == 0x2a, "unrelated channels preserved");
    m.fail_reg = NUWA_FLASH_REG_INT_RT_STS; m.fails_left = 1;
    CHECK(nuwa_flash_strobe_begin(&d, 250, 40) == -5 && !d.strobe_on, "no pulse on unreadable status");
}

int main(void) {
    test_strobe();
    test_probe();
    test_torch_sequence();
    test_faults_and_errors();
    test_boot_safety_shutdown();
    test_fault_gating_and_recovery();
    test_failure_recovery_and_idempotence();
    if (g_fails) {
        fprintf(stderr, "FAIL: %u/%u checks failed\n", g_fails, g_checks);
        return 1;
    }
    printf("PASS: nuwa_flash_host %u checks\n", g_checks);
    return 0;
}
