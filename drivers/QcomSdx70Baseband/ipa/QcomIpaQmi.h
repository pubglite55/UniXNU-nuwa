/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * SM8550 IPA v5.5 INIT_DRIVER (0x21) QMI message builder.
 * Uses dynamic hardware IPA_FLAVOR_0 / IPA_SHARED_MEM_SIZE validation,
 * modem_route_count = 11 (end index 10), SMEM 0x81d00000 item 497 (0xb000).
 */
#ifndef QCOM_IPA_QMI_H
#define QCOM_IPA_QMI_H

#include "coachz_ipa_qmi.h"
#include "QcomIpaV55.h"

#ifdef __cplusplus
extern "C" {
#endif

#define QCOM_IPA_V55_INIT_REQ_LEN 189u

static inline size_t qcom_ipa_v55_init_request(uint8_t *out, size_t room, uint16_t txn,
                                               uint32_t flavor, uint32_t shared,
                                               uint32_t platform, uint32_t q6_bytes,
                                               uint32_t q6_pa)
{
    if (!out || !txn || !qcom_ipa_v55_flavor_valid(flavor, shared) ||
        platform != CI_PLATFORM_MSM_ANDROID ||
        q6_bytes != QCOM_IPA_V55_SMEM_SIZE || (q6_pa & 7u) ||
        q6_pa < QCOM_IPA_V55_SMEM_BASE ||
        q6_pa > QCOM_IPA_V55_SMEM_BASE + QCOM_IPA_V55_SMEM_WINDOW - q6_bytes)
        return 0;

    const uint32_t route_end = QCOM_IPA_V55_MODEM_ROUTE_COUNT - 1u; /* 10 */
    struct ci_buf b = { out, room, 0, 0 };
    ci_header(&b, CI_QMI_REQUEST, txn, CI_INIT_DRIVER);
    ci_tlv_u32(&b, 0x10, platform);
    ci_tlv_pair(&b, 0x11, QCOM_IPA_SRAM_MODEM_HEADER,
                QCOM_IPA_SRAM_MODEM_HEADER + QCOM_IPA_SRAM_MODEM_HEADER_SZ - 1u);
    ci_tlv_pair(&b, 0x12, QCOM_IPA_SRAM_V4_ROUTE, route_end);
    ci_tlv_pair(&b, 0x13, QCOM_IPA_SRAM_V6_ROUTE, route_end);
    ci_tlv_u32(&b, 0x14, QCOM_IPA_SRAM_V4_FILTER);
    ci_tlv_u32(&b, 0x15, QCOM_IPA_SRAM_V6_FILTER);
    ci_tlv_pair(&b, 0x16, QCOM_IPA_SRAM_MODEM, QCOM_IPA_SRAM_MODEM_SZ);
    ci_tlv_u32(&b, 0x17, QCOM_IPA_V55_EP_WAN_RX);
    /* Omit TLV 0x18 (is_ssr_bootup / skip_uc_load) on initial cold boot, matching
     * official SM8550 dataipa ipa_qmi_service.c (sent only on SSR when uC is already loaded). */
    ci_tlv_pair(&b, 0x19, QCOM_IPA_SRAM_MODEM_PROC_CTX,
                QCOM_IPA_SRAM_MODEM_PROC_CTX + QCOM_IPA_SRAM_MODEM_PROC_CTX_SZ - 1u);
    ci_tlv_pair(&b, 0x1b, QCOM_IPA_SRAM_V4_ROUTE_HASHED, route_end);
    ci_tlv_pair(&b, 0x1c, QCOM_IPA_SRAM_V6_ROUTE_HASHED, route_end);
    ci_tlv_u32(&b, 0x1d, QCOM_IPA_SRAM_V4_FILTER_HASHED);
    ci_tlv_u32(&b, 0x1e, QCOM_IPA_SRAM_V6_FILTER_HASHED);
    ci_tlv_u32(&b, 0x1f, QCOM_IPA_SRAM_STATS_QUOTA_MODEM);
    ci_tlv_u32(&b, 0x20, QCOM_IPA_SRAM_STATS_QUOTA_SZ);
    /* SM8550 IPA v5.5 IPA_MEM_STATS_DROP: offset 0x3870, size 0x20 (Linux ipa_data-v5.5.c). */
    ci_tlv_u32(&b, 0x21, QCOM_IPA_SRAM_STATS_DROP);
    ci_tlv_u32(&b, 0x22, QCOM_IPA_SRAM_STATS_DROP_SZ);
    /* SM8550 IPA v5.5 Q6 FnR stats inside IPA_MEM_STATS_FILTER_ROUTE (0x2cd0, 0x0ba0):
     * Q6 owns indices 128..179 (52 * 16 = 0x340 B). */
    ci_u8(&b, 0x23); ci_u16(&b, 10);
    ci_u32(&b, QCOM_IPA_SRAM_STATS_FR); ci_u32(&b, QCOM_IPA_V55_Q6_FNR_STATS_SIZE);
    ci_u8(&b, QCOM_IPA_V55_Q6_FNR_START_IDX); ci_u8(&b, QCOM_IPA_V55_Q6_FNR_END_IDX);
    ci_tlv_pair(&b, 0x24, 0u, q6_bytes);
    /* Peripheral statistics occupy the first 2 KiB of SMEM item 497. */
    ci_tlv_pair(&b, 0x25, q6_pa, 2048u);
    return ci_finish(&b);
}

#ifdef __cplusplus
}
#endif

#endif /* QCOM_IPA_QMI_H */
