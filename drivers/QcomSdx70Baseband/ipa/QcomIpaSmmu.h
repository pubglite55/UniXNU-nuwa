/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8550 APPS SMMU (0x15000000) dynamic context bank, ASID, masked SMR allocator,
 * and IPA v5.5 AP stream (SID 0x4a0 only; uC SID 0x4a2 untouched) 4 KiB stage-1 mapper.
 */
#ifndef QCOM_IPA_SMMU_H
#define QCOM_IPA_SMMU_H

#include <stdbool.h>
#include <stdint.h>
#include "ArmSmmu4K.h"
#include "QcomIpaV55.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_APPS_SMMU_BASE        QCOM_IPA_V55_SMMU_BASE
#define QCOM_APPS_SMMU_SIZE        QCOM_IPA_V55_SMMU_SIZE
#define QCOM_APPS_SMMU_MAX_STREAMS 4u

struct qcom_apps_smmu_io {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);
    bool (*lock)(void *context);
    void (*unlock)(void *context);
    /* Nuwa denylist. Zero means "no extra banks".
     * QCOM_APPS_SMMU_DENY_LAST_BANK stands for banks-1 (shared top bypass).
     * require_lock nonzero: refuse before any MMIO unless lock and unlock are set.
     * Caller passes the live UFS / Wi-Fi / USB / DPU / Video bank indices. */
    const unsigned *deny_banks;
    unsigned deny_count;
    int require_lock;
};

struct qcom_apps_smmu_domain {
    unsigned bank, asid, pages, count;
    unsigned slots[QCOM_APPS_SMMU_MAX_STREAMS];
    uint16_t sids[QCOM_APPS_SMMU_MAX_STREAMS];
    uint16_t masks[QCOM_APPS_SMMU_MAX_STREAMS];
    bool routed;
    uint32_t id0, id1, id2;
    unsigned free_slots, unused_banks, exhausted;
};

#define QCOM_APPS_SMMU_DENY_LAST_BANK 0xffffffffu

/* 1 when bank is 0, past the end, banks-1, or listed. banks-1 is always denied. */
int qcom_apps_smmu_bank_denied(unsigned bank, unsigned banks,
                               const unsigned *deny, unsigned deny_count);

struct qcom_apps_smmu_sid_info {
    int32_t slot;      /* First matching SMR index, -1 if none */
    uint32_t smr;      /* Raw SMR value of first match */
    uint32_t s2cr;     /* Raw S2CR value of first match */
    uint32_t matches;  /* Total valid SMR entries overlapping target_sid */
};

int qcom_apps_smmu_pick(const struct qcom_apps_smmu_io *io,
                        const uint16_t *sids, const uint16_t *masks, unsigned count,
                        struct qcom_apps_smmu_domain *d);
/* Read-only scan of apps_smmu SMR/S2CR tables for entries matching target_sid. */
int qcom_apps_smmu_find_sid(const struct qcom_apps_smmu_io *io,
                            uint16_t target_sid,
                            struct qcom_apps_smmu_sid_info *out);
int qcom_apps_smmu_route(const struct qcom_apps_smmu_io *io,
                         struct qcom_apps_smmu_domain *d);
void qcom_apps_smmu_unroute(const struct qcom_apps_smmu_io *io,
                            struct qcom_apps_smmu_domain *d);

/* Extract hardware OAS (output address width in bits: 32, 36, 40, 42, 44, 48) from SMMU_IDR2. */
unsigned qcom_apps_smmu_oas_bits(uint32_t id2);

/* Build the 3 AP IPA v5.5 4 KiB SMMU ranges for SID 0x4a0 only:
 *   [0] IMEM 0x146a8000 (0x2000, identity)
 *   [1] DMA arena -> IOVA 0x20000000 (36/40-bit PA validated for high DRAM 0x8c0004000+)
 *   [2] SMEM item 497 (0xb000 inside 0x81d00000..0x81f00000, identity)
 * Rejects any attempt to route uC SID 0x4a2 or PA exceeding output_bits. */
int qcom_ipa_v55_ap_ranges(ArmSmmu4KRange *out, uint16_t sid, unsigned output_bits,
                           uint64_t arena_pa, uint32_t bytes,
                           uint32_t smem_offset, uint32_t smem_size);

#ifdef __cplusplus
}
#endif

#endif /* QCOM_IPA_SMMU_H */
