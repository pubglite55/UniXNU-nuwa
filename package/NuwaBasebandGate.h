/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Opt-in gate for SM8550 X70. baseband= absent or 0 is a strict no-op.
 * D64AP / 22G100 CommCenter (31,113,088 bytes, live pull) contains neither
 * 0x001FE0E1 nor 0x001F30E1 and no Mav16/Mav23/Mav25/D64AP string.
 * [待实机验证] baseband-chip-id= overrides; default is QCOM_SDX70_DEFAULT_CHIP_ID. */
#ifndef NUWA_BASEBAND_GATE_H
#define NUWA_BASEBAND_GATE_H
#include <stdint.h>
#include <string.h>
#ifndef QCOM_SDX70_DEFAULT_CHIP_ID
#define QCOM_SDX70_DEFAULT_CHIP_ID 0x001FE0E1u
#endif

static inline int nuwa_baseband_enabled_value(int present, int value)
{
    return present && value != 0;
}

/* Deeper radio stages require both the baseband master gate and their own explicit opt-in. */
static inline int nuwa_baseband_stage_enabled(int baseband_present, int baseband_value,
                                               int stage_present, int stage_value)
{
    return nuwa_baseband_enabled_value(baseband_present, baseband_value) &&
           nuwa_baseband_enabled_value(stage_present, stage_value);
}

/* 0 = do nothing (no MMIO, no SMMU, no SCM, no thread). -22 = missing cfg.
 * -16 = missing real sm8550_apps_smmu_lock callback. 1 = proceed. */
static inline int nuwa_baseband_start_decision(int present, int value, int has_cfg, int has_lock)
{
    if (!nuwa_baseband_enabled_value(present, value)) return 0;
    if (!has_cfg) return -22;
    if (!has_lock) return -16;
    return 1;
}

/* 1 = still disabled under lite=1. CommCenter stays disabled unless baseband is on. */
static inline int nuwa_lite_job_disabled(const char *label, unsigned length, int baseband_on)
{
    static const char cc[] = "com.apple.CommCenter";
    if (baseband_on && label && length == (unsigned)(sizeof(cc) - 1u) &&
        memcmp(label, cc, length) == 0)
        return 0;
    return 1;
}

static inline uint32_t nuwa_baseband_resolve_chip_id(int present, uint32_t value)
{
    if (present && value) return value;
    return QCOM_SDX70_DEFAULT_CHIP_ID;
}

#ifdef __cplusplus
extern "C" {
#endif
uint32_t nuwa_baseband_active_chip_id(void);
void nuwa_baseband_install_chip_id(int present, uint32_t value);
#ifdef __cplusplus
}
#endif
#endif
