/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test suite for package/NuwaHapticsCore.h (nuwa PM8550B 130 Hz / 2200 mV HAP525_HV). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../NuwaHapticsCore.h"

static unsigned g_checks = 0;
static unsigned g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

typedef struct {
    uint8_t regs[3][256];
    uint32_t write_count;
    uint32_t total_sleep_us;
    uint32_t busy_hpwr_reads;
    uint8_t play_seen_en;
    uint8_t play_last_on;
    uint8_t fault_clr_seen;
} MockPm8550b;

static int mock_read8(void *ctx, nuwa_hap_block_t blk, uint8_t reg, uint8_t *val) {
    MockPm8550b *m = (MockPm8550b *)ctx;
    if (blk == NUWA_HAP_BLK_CFG && reg == NUWA_HAP_CFG_HPWR_INTF && m->busy_hpwr_reads > 0) {
        m->busy_hpwr_reads--;
        *val = 1u;
        return 0;
    }
    *val = m->regs[blk][reg];
    return 0;
}

static int mock_write8(void *ctx, nuwa_hap_block_t blk, uint8_t reg, uint8_t val) {
    MockPm8550b *m = (MockPm8550b *)ctx;
    m->regs[blk][reg] = val;
    m->write_count++;
    if (blk == NUWA_HAP_BLK_CFG && reg == NUWA_HAP_CFG_SPMI_PLAY && (val & NUWA_HAP_PLAY_EN_BIT)) {
        m->play_seen_en = 1u;
        m->play_last_on = val;
    }
    if (blk == NUWA_HAP_BLK_CFG && reg == NUWA_HAP_CFG_FAULT_CLR && val == NUWA_HAP_FAULT_CLR_ALL) {
        m->fault_clr_seen = 1u;
        m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_FAULT_STATUS] = 0u;
    }
    return 0;
}

static void mock_sleep_us(void *ctx, uint32_t us) {
    MockPm8550b *m = (MockPm8550b *)ctx;
    m->total_sleep_us += us;
}

static void init_mock(MockPm8550b *m, nuwa_hap_dev_t *d) {
    memset(m, 0, sizeof *m);
    memset(d, 0, sizeof *d);
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_REV1] = 0x01u;
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_REV2] = NUWA_HAP_CFG_V4;
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_TYPE] = 0x1Bu;
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_SUBTYPE] = 0x01u;
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_HW_CONFIG] = NUWA_HAP_HV_DRIVER_BIT;
    m->regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_HPWR_INTF] = NUWA_HAP_HPWR_DISABLED;
    m->regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_REV2] = NUWA_HAP_PTN_V4;
    m->regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_REV1] = 0x02u;
    m->regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_REV2] = 0x00u;
    m->regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_CLAMP] = NUWA_HAP_CLAMP_5V_BIT;

    d->bus.read8 = mock_read8;
    d->bus.write8 = mock_write8;
    d->bus.sleep_us = mock_sleep_us;
    d->bus.ctx = m;
    d->has_hbst = 1u;
}

int main(void) {
    /* 1. nuwa 130 Hz / 2200 mV encoding helpers & safety clamps. */
    CHECK(nuwa_hap_encode_tlra(7692u) == 0x0602u, "nuwa 7692 us -> 1538 (0x0602)");
    CHECK(nuwa_hap_encode_tlra(0u) == 1u, "min TLRA clamp");
    CHECK(nuwa_hap_encode_tlra(99999u) == 0x0FFFu, "max TLRA clamp");

    CHECK(nuwa_hap_encode_vmax(2200u, 2200u, 1u, 1u) == 44u, "2200 mV HV = 44 * 50 mV");
    CHECK(nuwa_hap_encode_vmax(9000u, 2200u, 1u, 1u) == 44u, "continuous VMAX hard-capped at 2200 mV");
    CHECK(nuwa_hap_encode_vmax(5000u, 3600u, 1u, 1u) == 72u, "tap VMAX hard-capped at 3600 mV");
    CHECK(nuwa_hap_encode_vmax(2200u, 2200u, 0u, 0u) == 68u, "2200 mV MV = 68 * 32 mV");

    CHECK(nuwa_hap_clamp_duration_ms(0u) == 10u, "duration min 10 ms");
    CHECK(nuwa_hap_clamp_duration_ms(50u) == 50u, "duration passthrough");
    CHECK(nuwa_hap_clamp_duration_ms(99999u) == 2000u, "duration max 2000 ms");

    CHECK(nuwa_hap_strength_to_amp(0u) == 0u, "strength 0 -> 0");
    CHECK(nuwa_hap_strength_to_amp(1u) == 1u, "strength 1 -> >=1");
    CHECK(nuwa_hap_strength_to_amp(500u) == 64u, "strength 500 -> 64 (2's complement WF_SINE)");
    CHECK(nuwa_hap_strength_to_amp(1000u) == 0x7Fu, "strength 1000 -> 0x7F");
    CHECK(nuwa_hap_strength_to_amp(5000u) == 0x7Fu, "strength >1000 clamped to 0x7F");

    /* 2. Reject wrong hardware revision with zero register writes. */
    MockPm8550b m;
    nuwa_hap_dev_t d;
    init_mock(&m, &d);
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_REV2] = 0x02u;
    CHECK(nuwa_hap_probe_and_init(&d) == -106, "reject non-HAP525_HV revision");
    CHECK(m.write_count == 0u, "zero writes on wrong hardware revision");
    CHECK(d.initialized == 0u, "not marked initialized");
    CHECK(nuwa_hap_play_tap(&d, 800u) == -19, "refuse tap when uninitialized");
    CHECK(nuwa_hap_play_direct(&d, 800u, 50u) == -19, "refuse direct play when uninitialized");

    /* 3. Full Xiaomi 13 Pro (nuwa) HAP525_HV init verification. */
    init_mock(&m, &d);
    CHECK(nuwa_hap_probe_and_init(&d) == 0, "HAP525_HV probe & init succeeds");
    CHECK(d.initialized == 1u && d.is_hv == 1u && d.clamp_5v == 1u, "flags parsed");
    CHECK(d.hbst_rev == 0x0002u, "hBoost revision parsed");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_EN_CTL] == 0u, "idle HAPTICS_EN == 0 after init");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_SWR_ACCESS] == 0u, "SWR_ACCESS cleared on init");
    CHECK((m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_TRIG_PRIORITY] & NUWA_HAP_SWR_IGNORE_BIT) != 0u, "SWR_IGNORE enabled on init");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VMAX] == 44u, "init VMAX == 2200 mV (44 * 50 mV)");
    CHECK((m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_DRV_WF_SEL] & NUWA_HAP_DRV_WF_MASK) == NUWA_HAP_WF_SINE, "WF_SINE");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_BRAKE_MODE_CFG] == (NUWA_HAP_BRAKE_CL | NUWA_HAP_WF_SINE), "CL_BRAKE + SINE");
    CHECK(m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_BRAKE_AMP] == 0xFFu &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_BRAKE_AMP + 1] == 0x3Fu &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_BRAKE_AMP + 2] == 0x1Fu &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_BRAKE_AMP + 3] == 0u, "brake pattern loaded");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_TLRA_OL_HIGH] == 0x06u &&
          m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_TLRA_OL_LOW] == 0x02u, "nuwa LRA 7692 us programmed (0x0602)");
    CHECK(m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_PTRN1_TLRA_MSB] == 0x06u &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_PTRN1_TLRA_LSB] == 0x02u, "PATTERN1 7692 us programmed");
    CHECK(m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_PTRN1_CFG + 4 * 3 + 1] == 0x01u &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_PTRN1_CFG + 4 * 3 + 2] == 0x7Fu, "negative peak sample 0x17f");

    /* 4. Crisp PATTERN1 tap playback + clean shutdown. */
    m.play_seen_en = 0; m.fault_clr_seen = 0; m.total_sleep_us = 0;
    CHECK(nuwa_hap_play_tap(&d, 750u) == 0, "PATTERN1 tap succeeds");
    CHECK(m.fault_clr_seen == 1u, "faults cleared before tap");
    CHECK(m.play_seen_en == 1u && m.play_last_on == (NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_PAT_SRC_PATTERN1), "SPMI_PLAY PATTERN1 triggered");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VMAX] == 54u, "750/1000 * 3600 = 2700 mV -> 54 * 50 mV");
    CHECK((m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_AUTORES_CFG] & NUWA_HAP_AUTORES_EN_BIT) == 0u, "autores disabled for tap");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_SPMI_PLAY] == NUWA_HAP_PAT_SRC_PATTERN1, "PLAY_EN cleared after tap");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_EN_CTL] == 0u, "HAPTICS_EN == 0 after tap");
    CHECK(d.taps_ok == 1u && d.errors == 0u, "tap counter incremented");

    /* 5. DIRECT_PLAY playback + duration clamp + active braking + clean shutdown. */
    m.play_seen_en = 0; m.total_sleep_us = 0;
    CHECK(nuwa_hap_play_direct(&d, 800u, 5000u) == 0, "DIRECT_PLAY succeeds with clamped duration");
    CHECK(m.play_seen_en == 1u && m.play_last_on == (NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT),
          "SPMI_PLAY DIRECT_PLAY + BRAKE triggered");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VMAX] == 44u, "DIRECT_PLAY VMAX == 2200 mV");
    CHECK(m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_DIRECT_PLAY] == 102u, "800/1000 -> amp 102 (0x66)");
    CHECK((m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_AUTORES_CFG] & NUWA_HAP_AUTORES_EN_BIT) != 0u, "autores enabled for DIRECT_PLAY");
    CHECK(m.total_sleep_us >= 2000000u && m.total_sleep_us < 2050000u, "duration clamped to 2000 ms + brake poll");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_EN_CTL] == 0u, "HAPTICS_EN == 0 after DIRECT_PLAY");
    CHECK(d.pulses_ok == 1u && d.errors == 0u, "pulse counter incremented");

    /* 6. HPWR settle busy timeout triggers recovery toggle and safe error return. */
    m.busy_hpwr_reads = 20u;
    CHECK(nuwa_hap_play_tap(&d, 500u) == -16, "HPWR busy timeout returns EBUSY");
    CHECK(d.errors == 1u, "error counter incremented");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_EN_CTL] == 0u, "safe EN=0 after error recovery");

    /* 7. Mid-pulse diagnostic snapshot captures live HPWR/HBOOST/CFG registers. */
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_HPWR_INTF] = NUWA_HAP_HPWR_READY;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_DRV_DUTY_CFG] = 0x10u;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VMAX_HDRM] = 0x14u;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VSET_CFG] = 0x01u;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_LRA_IMPEDANCE] = 0x24u;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_STATUS_DATA_LSB] = 0x01u;
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_HPWR_INTF_CTL] = 0x00u;
    m.regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_HW_CTRL_FOLLOW] = 0xE0u;
    m.regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_VREG_EN] = 0x80u;
    m.regs[NUWA_HAP_BLK_HBST][NUWA_HAP_HBST_STATUS4] = 0x01u;
    nuwa_hap_diag_t diag = {0};
    CHECK(nuwa_hap_play_direct_diag(&d, 1000u, 300u, &diag) == 0, "DIRECT_PLAY with mid-pulse diag succeeds");
    CHECK(diag.hpwr_intf == NUWA_HAP_HPWR_READY && diag.en_ctl == NUWA_HAP_EN_BIT, "mid-pulse HPWR ready and EN=1");
    CHECK(diag.spmi_play == (NUWA_HAP_PLAY_EN_BIT | NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT), "mid-pulse SPMI_PLAY active");
    CHECK(diag.hbst_follow == 0xE0u && diag.hbst_vreg_en == 0x80u && diag.hbst_status4 == 0x01u, "mid-pulse HBOOST snapshot");
    CHECK(diag.drv_duty == 0x10u && diag.vmax_hdrm == 0x14u && diag.vset_cfg == 0x01u, "mid-pulse CFG snapshot");
    CHECK(diag.lra_imp == 0x24u && diag.mod_src == 0x01u && diag.ptn_direct == 0x7Fu, "mid-pulse coil impedance, mod_src, and direct amplitude");

    /* 8. Zero-strength no-op. */
    CHECK(nuwa_hap_play_tap(&d, 0u) == 0 && nuwa_hap_play_direct(&d, 0u, 100u) == 0, "strength 0 is no-op");

    /* 9. Real-time non-blocking DIRECT_PLAY streaming (2200 mV, live amp update, closed-loop brake stop). */
    m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_HPWR_INTF] = NUWA_HAP_HPWR_DISABLED;
    m.play_seen_en = 0; m.total_sleep_us = 0;
    const uint32_t pulses_before = d.pulses_ok;
    CHECK(nuwa_hap_stream_start_or_update(&d, 0x55u) == 0, "stream start succeeds");
    CHECK(d.streaming == 1u && d.cur_amp == 0x55u && d.pulses_ok == pulses_before + 1u, "stream state active");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_VMAX] == 44u, "stream VMAX == 2200 mV (44 * 50 mV)");
    CHECK(m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_DIRECT_PLAY] == 0x55u, "stream initial amp written");
    CHECK(m.total_sleep_us == 0u, "stream start does not sleep/block");
    const uint32_t writes_after_start = m.write_count;
    CHECK(nuwa_hap_stream_start_or_update(&d, 0x55u) == 0 && m.write_count == writes_after_start, "redundant amp update skipped");
    CHECK(nuwa_hap_stream_start_or_update(&d, 0xFFu) == 0 && d.cur_amp == 0x7Fu &&
          m.regs[NUWA_HAP_BLK_PTN][NUWA_HAP_PTN_DIRECT_PLAY] == 0x7Fu && m.write_count == writes_after_start + 1u,
          "live update clamps to 0x7F in 1 register write");
    CHECK(nuwa_hap_stream_stop(&d) == 0 && d.streaming == 0u && d.cur_amp == 0u, "stream stop succeeds");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_SPMI_PLAY] == (NUWA_HAP_BRAKE_EN_BIT | NUWA_HAP_PAT_SRC_DIRECT),
          "stream stop leaves BRAKE_EN set while clearing PLAY_EN");
    CHECK(m.regs[NUWA_HAP_BLK_CFG][NUWA_HAP_CFG_EN_CTL] == 0u, "stream stop disables module");

    if (g_fails) {
        fprintf(stderr, "nuwa_haptics_host: %u/%u FAILED\n", g_fails, g_checks);
        return 1;
    }
    printf("nuwa_haptics_host: PASS (%u checks)\n", g_checks);
    return 0;
}
