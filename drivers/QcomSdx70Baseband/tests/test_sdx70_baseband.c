/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Comprehensive host unit tests for QcomSdx70Baseband under C11 and C++17
 * with AddressSanitizer and UndefinedBehaviorSanitizer.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../include/QcomSdx70Baseband.h"
#include "../ipa/ArmSmmu4KContext.h"
#include "../ipa/ArmSmmu4KProgram.h"
#include "../ipa/QcomIpaConfig.h"
#include "../ipa/QcomIpaFilter.h"
#include "../ipa/QcomIpaRule.h"
#include "../ipa/QcomIpaTables.h"
#include "../ipa/QcomIpaPublish.h"
#include "../ipa/QcomIpaNotify.h"
#include "../ipa/QcomIpaStats.h"
#include "../ipa/QcomIpaWan.h"
#include "../transport/QcomSdx70Pas.h"
#include "../transport/QcomSdx70Assign.h"
#include "../transport/QcomSdx70LowMeta.h"
#include "../transport/QcomSmem.h"
#include "../transport/QcomGlink.h"
#include "../transport/QcomQrtr.h"
#include "../transport/QcomServReg.h"
#include "../transport/QcomRmtfs.h"
#include "../transport/QcomTftp.h"
#include "../commcenter/coachz_bb_sahara.h"
#include "../commcenter/coachz_bb_control.h"
#include "../commcenter/coachz_bb_esim.h"
#include "../commcenter/MarbleBsp18.h"
#include "../commcenter/XiguaBasebandBootState.h"
#include "../commcenter/XiguaModemUimPolicy.h"
#include "../commcenter/MarbleRadioStatus.h"
#include "../commcenter/MarbleCellularService.h"

#ifdef __cplusplus
#include "../ims/QcomModemWdsSession.h"
#include "../ims/XiguaImsDcmActivation.h"
#include "../ims/XiguaVoiceCallState.h"
#include "../ims/QcomNativeCall.h"
#include "../ims/QcomRingback.h"
#include "../commcenter/MarbleSimSlots.h"
#include "../commcenter/MarblePdc.h"
#endif

static int failures;
#define CHECK(c) do { \
    if (!(c)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        failures++; \
    } \
} while (0)

/* ------------------------------------------------------------------ 1. 64-bit deadlines */
static void test_control_context_64bit(void)
{
    XiguaBasebandControlContext unbounded = { 1ull, 0ull, 1u };
    CHECK(xigua_baseband_control_context_ready(unbounded, 0ull));
    CHECK(xigua_baseband_control_context_ready(unbounded, (uint64_t)UINT32_MAX + 86400000ull));
    CHECK(xigua_baseband_control_context_has_margin(unbounded, (uint64_t)UINT32_MAX + 1000ull, 25000ull));

    XiguaBasebandControlContext long_session = { 2ull, (uint64_t)UINT32_MAX + 60000ull, 1u };
    CHECK(xigua_baseband_control_context_ready(long_session, (uint64_t)UINT32_MAX + 59999ull));
    CHECK(!xigua_baseband_control_context_ready(long_session, (uint64_t)UINT32_MAX + 60000ull));
    CHECK(xigua_baseband_control_context_has_margin(long_session, (uint64_t)UINT32_MAX + 30000ull, 25000ull));
    CHECK(!xigua_baseband_control_context_has_margin(long_session, (uint64_t)UINT32_MAX + 40000ull, 25000ull));

    XiguaBasebandControlContext denied = { 3ull, 0ull, 0u };
    XiguaBasebandControlContext no_epoch = { 0ull, 0ull, 1u };
    CHECK(!xigua_baseband_control_context_ready(denied, 10ull));
    CHECK(!xigua_baseband_control_context_ready(no_epoch, 10ull));

    CHECK(xigua_baseband_control_context_deadline_ms(5000ull, 0ull) == 0ull);
    CHECK(xigua_baseband_control_context_deadline_ms(5000ull, 1000ull) == 6000ull);
    CHECK(xigua_baseband_control_context_deadline_ms(UINT64_MAX - 5ull, 100ull) == UINT64_MAX);

    XiguaNasControlOwner nas_unbounded = { 1ull, 0ull, 1u, 1u, 1u };
    CHECK(xigua_nas_control_ready(nas_unbounded, (uint64_t)UINT32_MAX + 50000ull));
    XiguaNasControlOwner nas_bounded = { 1ull, (uint64_t)UINT32_MAX + 100ull, 1u, 1u, 1u };
    CHECK(xigua_nas_control_ready(nas_bounded, (uint64_t)UINT32_MAX + 99ull));
    CHECK(!xigua_nas_control_ready(nas_bounded, (uint64_t)UINT32_MAX + 100ull));

    if (!failures) printf("PASS XiguaBasebandControlContext (64-bit monotonic ms)\n");
}

/* ------------------------------------------------------------------ 2. Queue bounds & dual-SIM */
static void test_queue_and_dual_sim(void)
{
    CHECK(CBS_CHIP_ID == QCOM_SDX70_DEFAULT_CHIP_ID || CBS_CHIP_ID == QCOM_SDX70_MAV25_CHIP_ID);
    CHECK(xbb_tx_admit(0, 0, 100, 0) == XbbTxAccept);
    CHECK(xbb_tx_admit(0, 0, 0, 0) == XbbTxInvalid);
    CHECK(xbb_tx_admit(0, 0, XBB_TX_FRAME_MAX + 1u, 0) == XbbTxInvalid);
    CHECK(xbb_tx_admit(XBB_TX_LIMIT - XBB_TX_CONTROL_SLOTS, 0, 100, 0) == XbbTxFull);
    CHECK(xbb_tx_admit(XBB_TX_LIMIT - XBB_TX_CONTROL_SLOTS, 0, 100, 1) == XbbTxAccept);

    uint8_t tlvs[CBD_ACTIVATION_DUAL_TLVS];
    uint8_t sdu[CBD_ACTIVATION_DUAL_TLVS + 16];
    const uint8_t iccid0[CBD_ICCID_BYTES] = { 0x89, 0x86, 0x00, 1, 2, 3, 4, 5, 6, 7 };
    const uint8_t imsi0[CBD_IMSI_BYTES]   = { 0x46, 0x00, 0x01, 2, 3, 4, 5, 0x6f };
    const uint8_t iccid1[CBD_ICCID_BYTES] = { 0x89, 0x86, 0x01, 9, 8, 7, 6, 5, 4, 3 };
    const uint8_t imsi1[CBD_IMSI_BYTES]   = { 0x46, 0x00, 0x11, 2, 3, 4, 5, 0x6f };
    uint32_t len = 0;

    uint32_t t = cbd_activation_state_dual(tlvs, sizeof tlvs, 0, NULL, NULL, 1, iccid1, imsi1, 0, 0);
    sdu[0] = 4; cbd_wr16(sdu + 1, 0); cbd_wr16(sdu + 3, CBD_BSP_ACTIVATION_REGISTER); cbd_wr16(sdu + 5, t);
    memcpy(sdu + 7, tlvs, t);
    CHECK(cbd_find(sdu, 7 + t, 0x4f, &len) && *cbd_find(sdu, 7 + t, 0x4f, &len) == CBD_PROVISIONED);
    CHECK(!cbd_find(sdu, 7 + t, 0x50, &len));
    CHECK(cbd_find(sdu, 7 + t, 0x51, &len) && *cbd_find(sdu, 7 + t, 0x51, &len) == CBD_CARD_PROVISIONED);

    t = cbd_activation_state_dual(tlvs, sizeof tlvs, 1, iccid0, imsi0, 1, iccid1, imsi1, 0, 1);
    cbd_wr16(sdu + 5, t);
    memcpy(sdu + 7, tlvs, t);
    CHECK(cbd_find(sdu, 7 + t, 0x50, &len) && *cbd_find(sdu, 7 + t, 0x50, &len) == CBD_CARD_PROVISIONED);
    CHECK(cbd_find(sdu, 7 + t, 0x51, &len) && *cbd_find(sdu, 7 + t, 0x51, &len) == CBD_CARD_PROVISIONED);

    if (!failures) printf("PASS QueueBounds + Dual-SIM BSP Activation\n");
}

/* ------------------------------------------------------------------ 3. SM8550 IPA v5.5 */
static void test_ipa_v55(void)
{
    /* Verify SM8550 IPA v5.5 constants and exact 6 src / 7 dst resource group words */
    CHECK(QCOM_IPA_V55_REG_BASE == 0x03f40000ull);
    CHECK(QCOM_IPA_V55_SHARED_BASE == 0x03f50000ull);
    CHECK(QCOM_IPA_V55_GSI_BASE == 0x03e04000ull);
    CHECK(QCOM_IPA_V55_IMEM_ADDR == 0x146a8000u && QCOM_IPA_V55_IMEM_SIZE == 0x2000u);
    CHECK(QCOM_IPA_V55_SMEM_BASE == 0x81d00000u && QCOM_IPA_V55_SMEM_ITEM == 497u && QCOM_IPA_V55_SMEM_SIZE == 0xb000u);
    CHECK(QCOM_IPA_V55_SID_AP == 0x04a0u && QCOM_IPA_V55_SID_UC == 0x04a2u);
    CHECK(QCOM_IPA_V55_MODEM_ROUTE_COUNT == 11u);
    CHECK(QCOM_IPA_V55_SRC_GROUP_COUNT == 6u && QCOM_IPA_V55_DST_GROUP_COUNT == 7u);

    /* Exact SM8550 IPA v5.5 register offsets verified against torvalds/linux ipa_reg-v5.5.c */
    CHECK(QCOM_IPA_REG_FLAVOR_0 == 0x0000u);
    CHECK(QCOM_IPA_REG_COMP_CFG == 0x0048u);
    CHECK(QCOM_IPA_REG_CLKON_CFG == 0x0050u);
    CHECK(QCOM_IPA_REG_ROUTE == 0x0054u);
    CHECK(QCOM_IPA_REG_SHARED_MEM_SIZE == 0x005cu);
    CHECK(QCOM_IPA_REG_QSB_MAX_WRITES == 0x0070u);
    CHECK(QCOM_IPA_REG_QSB_MAX_READS == 0x0074u);
    CHECK(QCOM_IPA_REG_FILT_ROUT_CACHE_FLUSH == 0x0404u);
    CHECK(QCOM_IPA_CACHE_FLUSH_ROUTER == 1u && QCOM_IPA_CACHE_FLUSH_FILTER == 16u);
    CHECK(QCOM_IPA_REG_PROC_CTX_BASE == 0x0478u);
    CHECK(QCOM_IPA_REG_QTIME_TIMESTAMP == 0x04acu);
    CHECK(QCOM_IPA_REG_QTIME_DIVIDER == 0x04b0u);
    CHECK(QCOM_IPA_REG_QTIME_GRANULARITY == 0x04b4u);
    /* IPA v5.5 QTIME_TIMESTAMP_CFG drops bits 7:0 (DPL fields removed in v5.5) */
    CHECK(MwTimestamp == ((14u << 8) | (24u << 16)));
    CHECK(mwDivider(0u, 1) == (0x80000000u | 191u));
    CHECK(mwDivider(0x800000bfu, 0) == 0xbfu);
    CHECK(mwDivider(0x800000bfu, 1) == 0x800000bfu);
    /* GSI 3.0 EE0 register offsets verified against torvalds/linux gsi_reg-v5.0.c */
    CHECK(QcomGsiStatus == 0x25000 && QcomGsiChCmd == 0x25008 && QcomGsiEvCmd == 0x25010);
    CHECK(QcomGsiParam2 == 0x25040 && QcomGsiParam4 == 0x25050);
    CHECK(QcomGsiTypeIrq == 0x25080 && QcomGsiTypeIrqMsk == 0x25088);
    CHECK(QcomGsiChIrq == 0x25090 && QcomGsiChClear == 0x25098);
    CHECK(QcomGsiEvIrq == 0x2509c && QcomGsiEvClear == 0x250a4);
    CHECK(QcomGsiIeobIrq == 0x250a8 && QcomGsiIeobIrqMsk == 0x250ac && QcomGsiIeobClear == 0x250b0);
    CHECK(QcomGsiTypeIeob == (1u << 3) && QcomGsiEvModt == 32);
    CHECK(QcomGsiGlobIrq == 0x25200 && QcomGsiErrorLog == 0x25240);
    /* SM8550 apps_smmu context bank GIC INTID mapping (sm8550.dtsi) */
    CHECK(qcom_ipa_v55_smmu_cb_intid(0u) == 129u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(21u) == 150u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(22u) == 213u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(33u) == 224u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(34u) == 347u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(64u) == 377u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(65u) == 427u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(79u) == 441u);
    CHECK(qcom_ipa_v55_smmu_cb_intid(80u) == 0u);

    /* Exact packed resource limits from Linux ipa_data-v5.5.c */
    CHECK(qcom_ipa_v55_rsrc_src[0][0] == 0x0a040903u); /* PKT_CONTEXTS UL(3,9) DL(4,10) */
    CHECK(qcom_ipa_v55_rsrc_src[0][2] == 0x3f003f01u); /* PKT_CONTEXTS URLLC(1,63) U_RX_QC(0,63) */
    CHECK(qcom_ipa_v55_rsrc_src[1][0] == 0x0c0c0909u); /* DESC_LISTS UL(9,9) DL(12,12) */
    CHECK(qcom_ipa_v55_rsrc_src[2][0] == 0x18180909u); /* DESC_BUFF UL(9,9) DL(24,24) */
    CHECK(qcom_ipa_v55_rsrc_src[4][0] == 0x10101616u); /* ACK_ENTRIES UL(22,22) DL(16,16) */
    CHECK(qcom_ipa_v55_rsrc_dst[0][0] == 0x05050606u); /* DATA_SECTORS UL(6,6) DL(5,5) */
    CHECK(qcom_ipa_v55_rsrc_dst[0][3] == 0x00002727u); /* DATA_SECTORS DRB_IP(39,39) */
    CHECK(qcom_ipa_v55_rsrc_dst[1][0] == 0x03000300u); /* DPS_DMARS UL(0,3) DL(0,3) */

    /* Dynamic IPA_FLAVOR_0 validation (must accept SM8550 flavor, reject 0 / all-ones / tiny pipes) */
    const uint32_t sm8550_flavor = 0x10181024u;
    const uint32_t sm8550_shared = 0x00000a00u; /* 0xa00 * 8 = 0x5000 */
    CHECK(qcom_ipa_v55_flavor_valid(sm8550_flavor, sm8550_shared));
    CHECK(!qcom_ipa_v55_flavor_valid(0u, sm8550_shared));
    CHECK(!qcom_ipa_v55_flavor_valid(0xffffffffu, sm8550_shared));
    CHECK(!qcom_ipa_v55_flavor_valid(sm8550_flavor, 0x0100u));

    /* SRAM canaries (must NOT clobber IPA_MEM_STATS_TETHERING at 0x2910..0x2cd0) */
    uint32_t *sram = (uint32_t *)calloc(QCOM_IPA_V55_SHARED_SIZE / 4u, 4u);
    CHECK(sram != NULL);
    CHECK(qcom_ipa_v55_sram_guards(sram, QCOM_IPA_V55_SHARED_SIZE, sm8550_flavor, sm8550_shared, 1) == 0);
    CHECK(sram[QCOM_IPA_SRAM_AP_V4_FILTER / 4u - 1u] == 0u && sram[QCOM_IPA_SRAM_AP_V4_FILTER / 4u - 2u] == 0u);
    CHECK(qcom_ipa_v55_sram_guards(sram, QCOM_IPA_V55_SHARED_SIZE, sm8550_flavor, sm8550_shared, 0) == 0);
    sram[QCOM_IPA_SRAM_STATS_FR / 4u - 1u] = 0x12345678u;
    CHECK(qcom_ipa_v55_sram_guards(sram, QCOM_IPA_V55_SHARED_SIZE, sm8550_flavor, sm8550_shared, 0) > 0);
    free(sram);

    /* SM8550 IPA v5.5 HW init register constants (ipa_reg-v5.5.c & ipa_data-v5.5.c) */
    CHECK(QCOM_IPA_V55_QSB_MAX_WRITES == 0x8cu);
    CHECK(QCOM_IPA_V55_QSB_MAX_READS == 0x0u);
    CHECK(QCOM_IPA_COMP_CFG_GSI_INORDER_DIS == 0x180u);
    CHECK(QCOM_IPA_V55_IDLE_DEBOUNCE_THRESH == 256u);
    CHECK(QCOM_IPA_V55_ROUTE_DEFAULT == 0x1010u);

    /* GSI 3.0 EE0 rings: CMD_TX(12,14), LAN_RX(13,16), WAN_TX(11,2), WAN_RX(1,24) */
    struct QcomGsiRing rings[4];
    for (unsigned i = 0; i < 4u; ++i)
        CHECK(qcom_gsi_ring(&rings[i], i, 32u, 32u, MwArena) == 0);
    CHECK(rings[0].channel == 12u && rings[0].endpoint == 14u && rings[0].tx == 1u);
    CHECK(rings[1].channel == 13u && rings[1].endpoint == 16u && rings[1].tx == 0u);
    CHECK(rings[2].channel == 11u && rings[2].endpoint == 2u  && rings[2].tx == 1u);
    CHECK(rings[3].channel == 1u  && rings[3].endpoint == 24u && rings[3].tx == 0u);
    CHECK(QCOM_IPA_V55_EP_MODEM_AP_RX == 22u && QCOM_IPA_V55_EP_WAN_RX == 24u);
    CHECK(QCOM_IPA_V55_GSI_INTID == 464u && QCOM_IPA_REG_IRQ_STTS == 0xc008u);
    CHECK(QCOM_IPA_ENDP_INIT_CTRL_STATUS == 0x68u && QCOM_IPA_ENDP_INIT_PROD_CFG == 0x6cu);
    CHECK(QCOM_IPA_V55_TX_INSTANCE_UL == 0u && QCOM_IPA_V55_TX_INSTANCE_DL == 1u);
    CHECK(QCOM_IPA_V55_WAN_TX_STATUS == 0x22du && MwRxFlags == 0x20200u);
    CHECK(QCOM_IPA_WAN_BASE_REG_COUNT == 19u && QCOM_IPA_WAN_TIMERS_REG_COUNT == 23u);
    CHECK(mwExpectedRegCount(0) == 19u && mwExpectedRegCount(1) == 23u);
    {
        volatile uint32_t wan[32], timers[12];
        memset((void *)wan, 0, sizeof(wan));
        memset((void *)timers, 0, sizeof(timers));
        wan[1] = 5u; wan[7] = 2u; wan[8] = 2u;
        timers[0] = 1u; timers[7] = 1u; timers[11] = 1u;
        wan[3] = 22u;
        CHECK(mwTransportReady(wan, timers) == 0);
        wan[3] = 23u;
        CHECK(mwTransportReady(wan, timers) == 1);
        timers[0] = 0u; timers[7] = 0u; timers[11] = 0u;
        wan[3] = 18u;
        CHECK(mwTransportReady(wan, timers) == 0);
        wan[3] = 19u;
        CHECK(mwTransportReady(wan, timers) == 1);
    }
    {
        unsigned found_status = 0u, found_rsrc = 0u, found_prod_cfg = 0u;
        for (unsigned i = 0; i < sizeof(mwProducer) / sizeof(*mwProducer); ++i)
            if (mwProducer[i].offset == 64u) {
                CHECK(mwProducer[i].value == 0x22du); found_status++;
            }
        for (unsigned i = 0; i < sizeof(mwConsumer) / sizeof(*mwConsumer); ++i) {
            if (mwConsumer[i].offset == 56u) { CHECK(mwConsumer[i].value == 1u); found_rsrc++; }
            if (mwConsumer[i].offset == QCOM_IPA_ENDP_INIT_PROD_CFG) {
                CHECK(mwConsumer[i].value == QCOM_IPA_V55_TX_INSTANCE_DL); found_prod_cfg++;
            }
        }
        CHECK(found_status == 1u && found_rsrc == 1u && found_prod_cfg == 1u);
    }

    /* IPA v5.5 INIT_DRIVER QMI message TLVs (cold boot omits TLV 0x18 is_ssr_bootup) */
    uint8_t qmi[256];
    const size_t n = qcom_ipa_v55_init_request(qmi, sizeof(qmi), 1u, sm8550_flavor, sm8550_shared,
                                               CI_PLATFORM_MSM_ANDROID, QCOM_IPA_V55_SMEM_SIZE,
                                               QCOM_IPA_V55_SMEM_BASE + 0x10000u);
    CHECK(n == QCOM_IPA_V55_INIT_REQ_LEN && n == 189u);
    struct ci_msg m;
    CHECK(ci_parse(qmi, n, &m) && m.id == CI_INIT_DRIVER && m.type == CI_QMI_REQUEST);
    uint16_t tlen = 0;
    const uint8_t *v4r = ci_find(&m, 0x12u, &tlen);
    CHECK(v4r && tlen == 8u && ci_le32(v4r) == QCOM_IPA_SRAM_V4_ROUTE && ci_le32(v4r + 4) == 10u);
    const uint8_t *ctrl_ep = ci_find(&m, 0x17u, &tlen);
    CHECK(ctrl_ep && tlen == 4u && ci_le32(ctrl_ep) == 24u);
    CHECK(ci_find(&m, 0x18u, &tlen) == NULL);
    const uint8_t *drop_base = ci_find(&m, 0x21u, &tlen);
    CHECK(drop_base && tlen == 4u && ci_le32(drop_base) == QCOM_IPA_SRAM_STATS_DROP && ci_le32(drop_base) == 0x3870u);
    const uint8_t *drop_sz = ci_find(&m, 0x22u, &tlen);
    CHECK(drop_sz && tlen == 4u && ci_le32(drop_sz) == QCOM_IPA_SRAM_STATS_DROP_SZ && ci_le32(drop_sz) == 0x20u);
    const uint8_t *fnr = ci_find(&m, 0x23u, &tlen);
    CHECK(fnr && tlen == 10u && ci_le32(fnr) == QCOM_IPA_SRAM_STATS_FR &&
          ci_le32(fnr + 4) == QCOM_IPA_V55_Q6_FNR_STATS_SIZE &&
          fnr[8] == QCOM_IPA_V55_Q6_FNR_START_IDX && fnr[9] == QCOM_IPA_V55_Q6_FNR_END_IDX &&
          ((uint32_t)fnr[9] + 1u) * 16u <= QCOM_IPA_SRAM_STATS_FR_SZ);
    const uint8_t *q6s = ci_find(&m, 0x24u, &tlen);
    CHECK(q6s && tlen == 8u && ci_le32(q6s + 4) == QCOM_IPA_V55_SMEM_SIZE);
    const uint8_t *q6p = ci_find(&m, 0x25u, &tlen);
    CHECK(q6p && tlen == 8u && ci_le32(q6p) == QCOM_IPA_V55_SMEM_BASE + 0x10000u && ci_le32(q6p + 4) == 2048u);

    /* Peripheral stats init */
    uint32_t stats[512];
    memset(stats, 0, sizeof(stats));
    CHECK(marble_ipa_stats_init(stats, sizeof(stats)) == 0);
    CHECK(stats[0] == 12u);

    if (!failures) printf("PASS SM8550 IPA v5.5 (resources, guards, GSI 3.0, QMI 0x31)\n");
}

/* ------------------------------------------------------------------ 3b. IPA Tables, WAN Rules, Handshake */
static void test_ipa_tables_wan_and_handshake(void)
{
    /* 1. Verify IPA v5.5 table init (slots 1..7) & filter pipe bitmap 0x94e6 */
    uint64_t *arena = (uint64_t *)calloc(MwArena / 8u, 8u);
    CHECK(arena != NULL);
    struct MarbleIpaImmediate init_cmd[7];
    memset(init_cmd, 0, sizeof(init_cmd));
    CHECK(marble_ipa_tables(arena, MwArena, init_cmd) == 0);
    const uint64_t expected_bitmap =
        (1ull << 1) | (1ull << 2) | (1ull << 5) | (1ull << 6) |
        (1ull << 7) | (1ull << 10) | (1ull << 12) | (1ull << 15);
    CHECK(expected_bitmap == 0x94e6ull);
    CHECK(arena[0xa100 / 8u] == expected_bitmap);
    for (unsigned i = 0; i < 19u; ++i) CHECK(arena[0xa000 / 8u + i] == 0x10001ull);
    for (unsigned i = 1u; i <= 8u; ++i) CHECK(arena[0xa100 / 8u + i] == 0x10001ull);
    CHECK(init_cmd[0].opcode == 9u && init_cmd[1].opcode == 19u && init_cmd[2].opcode == 19u);
    CHECK(init_cmd[3].opcode == 7u && init_cmd[4].opcode == 8u &&
          init_cmd[5].opcode == 3u && init_cmd[6].opcode == 4u);
    for (unsigned slot = 1u; slot <= 7u; ++slot) {
        CHECK(marble_ipa_table_tre((uint32_t *)arena, MwArena, slot, &init_cmd[slot - 1u]) == 0);
        const uint32_t *tre = ((const uint32_t *)arena) + 4u * slot;
        CHECK(tre[0] == 0x20008000u + 32u * slot && tre[2] == init_cmd[slot - 1u].opcode && tre[3] == 0x30600u);
    }

    /* 2. Stage QMI 0x23 filter rule -> rule tables -> WAN publish slots 8..12 -> 0x24 notify */
    uint8_t req23[256];
    memset(req23, 0, sizeof(req23));
    struct ci_buf b = { req23, sizeof(req23), 0, 0 };
    ci_header(&b, CI_QMI_REQUEST, 7u, 0x23u);
    /* TLV 0x15: filter_spec_ex_list (1 rule, MarbleRuleSize=173 bytes:
     * ip=0 (IPv4), bitmap=0x0002 (protocol), r[8]=1, r[9]=6 (TCP),
     * action=0, rt_tbl_valid=1, route=1, mux_valid=0, rule_id=0x42, hashable=0) */
    uint8_t rule_tlv[1 + MarbleRuleSize];
    memset(rule_tlv, 0, sizeof(rule_tlv));
    rule_tlv[0] = 1u; /* count = 1 */
    rule_tlv[1 + 0] = 0u;    /* IPv4 */
    rule_tlv[1 + 4] = 0x02u; /* bitmap = (1 << 1) = protocol equation */
    rule_tlv[1 + 8] = 1u;    /* protocol equation enabled */
    rule_tlv[1 + 9] = 6u;    /* TCP */
    rule_tlv[1 + 154] = 0u;  /* action = pass to routing */
    rule_tlv[1 + 158] = 1u;  /* rt_tbl_hdl_valid = 1 */
    rule_tlv[1 + 159] = 1u;  /* route table index = 1 */
    rule_tlv[1 + 163] = 0u;  /* mux_id_valid = 0 */
    rule_tlv[1 + 168] = 0x42u; /* modem rule ID = 0x42 */
    rule_tlv[1 + 172] = 0u;  /* hashable = 0 (v4 linear table -> used[0]) */
    ci_u8(&b, 0x15u); ci_u16(&b, (uint16_t)sizeof(rule_tlv)); ci_put(&b, rule_tlv, sizeof(rule_tlv));
    const size_t req23_len = ci_finish(&b);
    CHECK(req23_len == CI_QMI_HDR + 3u + sizeof(rule_tlv));

    struct ci_msg m23;
    CHECK(ci_parse(req23, req23_len, &m23));
    struct MarbleFilterCache cache;
    memset(&cache, 0, sizeof(cache));
    CHECK(marble_stage_filters(&cache, &m23) == 0);
    CHECK(cache.count == 1u && cache.generation == 1u);

    uint8_t rsp23[64];
    CHECK(marble_filter_reply(&cache, 7u, rsp23, sizeof(rsp23)) > 14u);

    unsigned used[4] = { 0, 0, 0, 0 };
    CHECK(marble_ipa_rule_tables(&cache, ((uint8_t *)arena) + 0xc000u, 0x4000u, used) == 0);
    CHECK(used[0] > 0u && used[0] <= 4088u && (used[0] & 7u) == 0u);

    struct MarbleIpaImmediate wan_cmd[5];
    memset(wan_cmd, 0, sizeof(wan_cmd));
    CHECK(marble_wan_commands(arena, MwArena, used, wan_cmd) == 0);
    CHECK(wan_cmd[0].opcode == 12u); /* REGISTER_WRITE cache flush to 0x404 */
    CHECK(((wan_cmd[0].data[0] >> 16) & 0xffffu) == QCOM_IPA_REG_FILT_ROUT_CACHE_FLUSH);
    CHECK(wan_cmd[0].data[1] == QCOM_IPA_CACHE_FLUSH_FILTER);
    CHECK(marble_wan_header(0u) == 0x1318u && marble_wan_header(1u) == 0x1298u &&
          marble_wan_header(2u) == 0x1418u && marble_wan_header(3u) == 0x1398u);
    for (unsigned i = 0; i < 5u; ++i)
        CHECK(marble_ipa_table_tre((uint32_t *)arena, MwArena, 8u + i, &wan_cmd[i]) == 0);

    volatile int32_t pub[12] = { 1, 1, 0, 0, 0, 0, 12, 0, 5, 4, 1, 0 };
    uint8_t notif[128];
    const size_t notif_len = marble_ipa_notify(&cache, pub, notif, sizeof(notif));
    CHECK(notif_len > 20u);
    struct ci_msg mn;
    CHECK(ci_parse(notif, notif_len, &mn) && mn.id == 0x24u && mn.txn == 2u);

    uint8_t notif_rsp[32];
    const size_t nrsp_len = ci_success_rsp(notif_rsp, sizeof(notif_rsp), 2u, 0x24u);
    CHECK(marble_ipa_notify_reply(notif_rsp, nrsp_len) == 0);

    /* 2b. Scalar TLVs 0x11..0x13, 0x16 alias, bank 1 staging, notify txn, ring wrap, 0-rule clear, error reply */
    {
        uint8_t r16[1 + MarbleRuleSize];
        memset(r16, 0, sizeof(r16));
        r16[0] = 1u;
        r16[1 + 4] = 0x02u; r16[1 + 8] = 1u; r16[1 + 9] = 17u;
        r16[1 + 158] = 1u; r16[1 + 159] = 2u; r16[1 + 168] = 0x51u;
        uint8_t req2[512];
        memset(req2, 0, sizeof(req2));
        struct ci_buf b2 = { req2, sizeof(req2), 0, 0 };
        ci_header(&b2, CI_QMI_REQUEST, 8u, 0x23u);
        ci_tlv_u32(&b2, 0x11u, QCOM_IPA_V55_EP_WAN_TX);
        ci_tlv_u32(&b2, 0x12u, 1u);
        ci_tlv_u32(&b2, 0x13u, 0u);
        ci_u8(&b2, 0x16u); ci_u16(&b2, (uint16_t)sizeof(r16)); ci_put(&b2, r16, sizeof(r16));
        const size_t req2_len = ci_finish(&b2);
        struct ci_msg m2;
        CHECK(req2_len && ci_parse(req2, req2_len, &m2));
        CHECK(marble_stage_filters(&cache, &m2) == 0);
        CHECK(cache.count == 1u && cache.generation == 2u);
        unsigned used2[4] = { 0, 0, 0, 0 };
        CHECK(marble_ipa_rule_tables(&cache, ((uint8_t *)arena) + marble_wan_bank_offset(1u),
                                     MarbleWanBankBytes, used2) == 0);
        CHECK(used2[0] > 0u && (used2[0] & 7u) == 0u);
        struct MarbleIpaImmediate wan2[5];
        memset(wan2, 0, sizeof(wan2));
        CHECK(marble_wan_commands_bank(arena, MwArena, 1u, used2, wan2) == 0);
        CHECK(arena[0xb000 / 8u] == 0x20014000u && arena[0xb000 / 8u + 1u] == 0x10001u);
        CHECK(marble_ipa_table_tre((uint32_t *)arena, MwArena, 13u, &wan2[0]) == 0);
        CHECK(marble_ipa_table_tre((uint32_t *)arena, MwArena, 256u, &wan2[0]) == 0);
        {
            const uint32_t *tre13 = ((const uint32_t *)arena) + 4u * 13u;
            CHECK(tre13[0] == 0x20008000u + 32u * 13u && tre13[2] == 12u);
            const uint32_t *tre256 = (const uint32_t *)arena;
            CHECK(tre256[0] == 0x20008000u && tre256[2] == 12u);
        }
        volatile int32_t pub2[12] = { 1, 1, 0, 0, 0, 0, 12, 0, 5, 4, 2, 0 };
        uint8_t n2[128];
        const size_t n2_len = marble_ipa_notify_txn(&cache, pub2, 3u, n2, sizeof(n2));
        CHECK(n2_len > 20u);
        struct ci_msg mn2;
        CHECK(ci_parse(n2, n2_len, &mn2) && mn2.txn == 3u && mn2.id == 0x24u);
        uint8_t rsp2[32];
        const size_t rsp2_len = ci_success_rsp(rsp2, sizeof(rsp2), 3u, 0x24u);
        CHECK(marble_ipa_notify_reply_txn(rsp2, rsp2_len, 3u) == 0);
        CHECK(marble_ipa_notify_reply(rsp2, rsp2_len) == -2);
        uint8_t clr[32];
        struct ci_buf bc = { clr, sizeof(clr), 0, 0 };
        ci_header(&bc, CI_QMI_REQUEST, 9u, 0x23u);
        ci_tlv_u32(&bc, 0x11u, QCOM_IPA_V55_EP_WAN_TX);
        ci_tlv_u32(&bc, 0x12u, 0u);
        ci_tlv_u32(&bc, 0x13u, 0u);
        const size_t clr_len = ci_finish(&bc);
        struct ci_msg mc;
        CHECK(clr_len && ci_parse(clr, clr_len, &mc));
        CHECK(marble_stage_filters(&cache, &mc) == 0);
        CHECK(cache.count == 0u && cache.generation == 3u);
        unsigned used3[4] = { 0, 0, 0, 0 };
        CHECK(marble_ipa_rule_tables(&cache, ((uint8_t *)arena) + marble_wan_bank_offset(0u),
                                     MarbleWanBankBytes, used3) == 0);
        CHECK(used3[0] == 0u && used3[1] == 0u && used3[2] == 0u && used3[3] == 0u);
        volatile int32_t pub3[12] = { 1, 1, 0, 0, 0, 0, 12, 0, 5, 4, 3, 0 };
        CHECK(marble_ipa_notify_txn(&cache, pub3, 4u, n2, sizeof(n2)) > 16u);
        uint8_t bad[32];
        struct ci_buf bb = { bad, sizeof(bad), 0, 0 };
        ci_header(&bb, CI_QMI_REQUEST, 10u, 0x23u);
        ci_tlv_u32(&bb, 0x11u, QCOM_IPA_V55_EP_WAN_TX);
        const size_t bad_len = ci_finish(&bb);
        struct ci_msg mb;
        CHECK(bad_len && ci_parse(bad, bad_len, &mb));
        CHECK(marble_stage_filters(&cache, &mb) == -3);
        uint8_t err[32];
        const size_t err_len = marble_filter_error_reply(11u, 0u, err, sizeof(err));
        struct ci_msg me;
        uint16_t qerr = 0xffffu;
        CHECK(err_len && ci_parse(err, err_len, &me) && me.txn == 11u && me.id == 0x23u &&
              me.type == CI_QMI_RESPONSE && ci_result(&me, &qerr) != 0 && qerr == MarbleQmiErrInternal);
    }
    free(arena);

    /* 3. Handshake deadlock regression: modem sends 0x20 + 0x35 BEFORE 0x21 reply */
    struct ci_handshake hs;
    ci_setup(&hs);
    ci_on_indication_register_answered(&hs);
    CHECK(ci_ready_step(&hs).send_init_complete == 0);
    ci_on_driver_init_complete_answered(&hs);
    CHECK(ci_ready_step(&hs).send_init_complete == 0);
    /* Now 0x21 INIT_DRIVER reply succeeds -> calling ci_ready_step MUST emit 0x22! */
    ci_on_init_driver_success(&hs);
    struct ci_step step = ci_ready_step(&hs);
    CHECK(step.send_init_complete == 1 && step.start_modem == 0);
    ci_indication_sent(&hs);
    step = ci_ready_step(&hs);
    CHECK(step.send_init_complete == 0 && step.start_modem == 1 && hs.initial_boot == 0);

    /* Verify normal ordering too: 0x21 first, then 0x20, then 0x35 */
    ci_setup(&hs);
    ci_on_init_driver_success(&hs);
    CHECK(ci_ready_step(&hs).send_init_complete == 0);
    ci_on_indication_register_answered(&hs);
    CHECK(ci_ready_step(&hs).send_init_complete == 0);
    ci_on_driver_init_complete_answered(&hs);
    CHECK(ci_ready_step(&hs).send_init_complete == 1);

    if (!failures) printf("PASS IPA v5.5 Tables, WAN Rules (slots 8..12), 0x24 Notify & Handshake Deadlock Fix\n");
}

/* ------------------------------------------------------------------ 3c. SMEM 497 Allocation in mpssPart */
static void wr32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static void test_smem_497_mpss_alloc(void)
{
    const uint32_t smem_size = 0x40000u; /* 256 KiB synthetic SMEM image */
    uint8_t *mem = (uint8_t *)calloc(1u, smem_size);
    CHECK(mem != NULL);

    /* Build SMEM TOC at end of SMEM (last 4 KiB): magic "$TOC", version=1, num=1, header=32 bytes */
    const uint32_t ptable_off = smem_size - 4096u;
    wr32_le(mem + ptable_off + 0u, 0x434f5424u); /* "$TOC" */
    wr32_le(mem + ptable_off + 4u, 1u);          /* version 1 */
    wr32_le(mem + ptable_off + 8u, 1u);          /* 1 entry */

    /* Entry 0 at ptable_off + 32 (TOC_HEADER): APPS(0) <-> MPSS(1), offset=0x1000, size=0x20000, cacheline=64 */
    const uint32_t part_off = 0x1000u, part_sz = 0x20000u;
    wr32_le(mem + ptable_off + 32u + 0u, part_off);
    wr32_le(mem + ptable_off + 32u + 4u, part_sz);
    wr32_le(mem + ptable_off + 32u + 8u, 0u);
    wr16_le(mem + ptable_off + 32u + 12u, QCOM_SMEM_HOST_APPS);
    wr16_le(mem + ptable_off + 32u + 14u, 1u); /* HOST_MPSS */
    wr32_le(mem + ptable_off + 32u + 16u, 64u);

    /* Private partition header at part_off: magic "$PRT", host0=0, host1=1, size, free_uncached=32, free_cached=part_sz */
    wr32_le(mem + part_off + 0u, 0x54525024u);
    wr16_le(mem + part_off + 4u, QCOM_SMEM_HOST_APPS);
    wr16_le(mem + part_off + 6u, 1u);
    wr32_le(mem + part_off + 8u, part_sz);
    wr32_le(mem + part_off + 12u, 32u);
    wr32_le(mem + part_off + 16u, part_sz);

    const QcomSmem smem = { mem, smem_size };
    QcomSmemPartition mpssPart;
    memset(&mpssPart, 0, sizeof(mpssPart));
    CHECK(qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, 1u, &mpssPart) == QcomSmemOk);

    uint32_t off = 0, sz = 0;
    CHECK(qcom_smem_find(&smem, &mpssPart, QCOM_IPA_V55_SMEM_ITEM, &off, &sz) == QcomSmemMissing);
    CHECK(qcom_smem_alloc(&smem, &mpssPart, QCOM_IPA_V55_SMEM_ITEM, QCOM_IPA_V55_SMEM_SIZE) == QcomSmemOk);
    /* Second allocation returns QcomSmemExists and preserves existing item */
    CHECK(qcom_smem_alloc(&smem, &mpssPart, QCOM_IPA_V55_SMEM_ITEM, QCOM_IPA_V55_SMEM_SIZE) == QcomSmemExists);
    CHECK(qcom_smem_find(&smem, &mpssPart, QCOM_IPA_V55_SMEM_ITEM, &off, &sz) == QcomSmemOk);
    CHECK(sz == QCOM_IPA_V55_SMEM_SIZE && (off & 7u) == 0u && off > part_off && off + sz <= part_off + part_sz);

    /* Verify allocated SMEM 497 range is valid for IPA v5.5 SMMU and peripheral stats init */
    ArmSmmu4KRange ranges[3];
    CHECK(qcom_ipa_v55_ap_ranges(ranges, QCOM_IPA_V55_SID_AP, 36u, 0x8d4000000ull, MwArena, off, sz) == 0);
    CHECK(marble_ipa_stats_init((volatile uint32_t *)(mem + off), sz) == 0);
    CHECK(((uint32_t *)(mem + off))[0] == 12u);

    free(mem);
    if (!failures) printf("PASS SMEM Item 497 (0xb000) Allocation & Lookup in mpssPart\n");
}

/* ------------------------------------------------------------------ 3d. Multi-Service Bootstage & RadioPeers */
struct FakeControlSvc {
    unsigned stage;
    unsigned updates;
};
static int fake_apply_bootstage(void *svc, unsigned stage)
{
    struct FakeControlSvc *c = (struct FakeControlSvc *)svc;
    c->stage = stage;
    c->updates++;
    return 1;
}

struct FakeRadioTestCtx {
    uint32_t peer_node[4], peer_port[4];
    unsigned dcm_announced;
    unsigned dcm_ready;
    unsigned del_count;
};
static void fake_update_dcm(struct FakeRadioTestCtx *ctx)
{
    ctx->dcm_ready = (ctx->dcm_announced && ctx->peer_port[3] != 0u) ? 1u : 0u;
}
static void fake_qrtr_new_server(void *c, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    struct FakeRadioTestCtx *ctx = (struct FakeRadioTestCtx *)c;
    if (inst == 1u && port) {
        for (unsigned i = 0; i < 4u; ++i) {
            if (marble_radio_queries[i].service == svc) {
                ctx->peer_node[i] = node;
                ctx->peer_port[i] = port;
            }
        }
        fake_update_dcm(ctx);
    }
}
static void fake_qrtr_del_server(void *c, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    struct FakeRadioTestCtx *ctx = (struct FakeRadioTestCtx *)c;
    (void)inst;
    ctx->del_count++;
    for (unsigned i = 0; i < 4u; ++i) {
        if (marble_radio_queries[i].service == svc &&
            ctx->peer_node[i] == node && ctx->peer_port[i] == port) {
            ctx->peer_node[i] = 0u;
            ctx->peer_port[i] = 0u;
        }
    }
    fake_update_dcm(ctx);
}

static void build_qrtr_ctrl_pkt(uint8_t out[QRTR_HDR_LEN + QRTR_CTRL_LEN],
                                uint32_t type, uint32_t svc, uint32_t inst, uint32_t node, uint32_t port)
{
    memset(out, 0, QRTR_HDR_LEN + QRTR_CTRL_LEN);
    wr32_le(out + 0u, QRTR_PROTO_VER_1);
    wr32_le(out + 4u, type);
    wr32_le(out + 8u, node);
    wr32_le(out + 12u, QRTR_PORT_CTRL);
    wr32_le(out + 20u, QRTR_CTRL_LEN);
    wr32_le(out + 24u, QRTR_LOCAL_NODE);
    wr32_le(out + 28u, QRTR_PORT_CTRL);
    wr32_le(out + QRTR_HDR_LEN + 0u, type);
    wr32_le(out + QRTR_HDR_LEN + 4u, svc);
    wr32_le(out + QRTR_HDR_LEN + 8u, inst);
    wr32_le(out + QRTR_HDR_LEN + 12u, node);
    wr32_le(out + QRTR_HDR_LEN + 16u, port);
}

static void test_bootstage_and_radio_peers(void)
{
    /* 1. Multi-service bootstage sync: all 4 control services start at 0, move 0 -> 3 -> 0 together */
    CHECK(XIGUA_CTRL_COUNT == 4);
    struct XiguaBootstageSync sync;
    memset(&sync, 0, sizeof(sync));
    struct FakeControlSvc pci = { 99u, 0u }, acipc_bb = { 99u, 0u }, acipc = { 99u, 0u }, mav = { 99u, 0u };
    CHECK(xigua_bootstage_sync_register(&sync, XIGUA_CTRL_PCI, &pci, fake_apply_bootstage) == 1u);
    CHECK(xigua_bootstage_sync_register(&sync, XIGUA_CTRL_ACIPC_BB, &acipc_bb, fake_apply_bootstage) == 1u);
    CHECK(xigua_bootstage_sync_register(&sync, XIGUA_CTRL_PCI_MAV, &mav, fake_apply_bootstage) == 1u);
    CHECK(pci.stage == 0u && acipc_bb.stage == 0u && mav.stage == 0u);

    CHECK(xigua_bootstage_sync_publish(&sync, 3u, fake_apply_bootstage) == 3u);
    CHECK(sync.published == 3u && pci.stage == 3u && acipc_bb.stage == 3u && mav.stage == 3u);

    /* Late registration of IOAppleConvergedIPCControl immediately catches up to stage 3 */
    CHECK(xigua_bootstage_sync_register(&sync, XIGUA_CTRL_ACIPC, &acipc, fake_apply_bootstage) == 1u);
    CHECK(acipc.stage == 3u);

    /* Duplicate publish is a no-op */
    CHECK(xigua_bootstage_sync_publish(&sync, 3u, fake_apply_bootstage) == 0u);

    /* Transition back to 0 updates all 4 simultaneously */
    CHECK(xigua_bootstage_sync_publish(&sync, 0u, fake_apply_bootstage) == 4u);
    CHECK(sync.published == 0u && pci.stage == 0u && acipc_bb.stage == 0u && acipc.stage == 0u && mav.stage == 0u);

    /* Transition 0 -> 3 updates all 4 simultaneously */
    CHECK(xigua_bootstage_sync_publish(&sync, 3u, fake_apply_bootstage) == 4u);
    CHECK(sync.published == 3u && pci.stage == 3u && acipc_bb.stage == 3u && acipc.stage == 3u && mav.stage == 3u);

    /* Early bootstage==0 + CBC_POWER trap fix: do NOT retire bb_native_boot before DMS exits err 0x4a / mode=5 */
    unsigned power_gated = 0u;
    CHECK(xigua_baseband_boot_power_gate_update(0u, 1u, 0u, 0u, 0u, &power_gated) == 0u && power_gated == 0u);
    CHECK(xigua_baseband_boot_power_gate_update(0u, 1u, 1u, 0u, 0u, &power_gated) == 0u && power_gated == 0u);
    /* Once DMS has reached a ready mode, explicit CBC_POWER(0) gates & retires bootstage; CBC_POWER(1) un-gates */
    CHECK(xigua_baseband_boot_power_gate_update(0u, 1u, 0u, 1u, 0u, &power_gated) == 1u && power_gated == 1u);
    CHECK(xigua_baseband_boot_power_gate_update(0u, 1u, 1u, 1u, 0u, &power_gated) == 0u && power_gated == 0u);
    /* Active ABP reset or explicit CBC_RESET_MODEM always retires bb_native_boot */
    CHECK(xigua_baseband_boot_power_gate_update(0u, 1u, 0u, 0u, 1u, &power_gated) == 1u && power_gated == 1u);
    CHECK(xigua_baseband_boot_power_gate_update(1u, 0u, 1u, 0u, 0u, &power_gated) == 1u && power_gated == 0u);

    /* Post-IPA DPM/WDA gating & re-negotiation + SM8550 endpoint 24 + MarbleCellReport BBFW telemetry layout */
    CHECK(QCOM_BASEBAND_MODEM_TX_ENDPOINT == 24u);
    CHECK(sizeof(struct MarbleCellReport) == MARBLE_NET_REPORT_TOTAL_WORDS * sizeof(int32_t));
    CHECK(MARBLE_NET_REPORT_BASE_WORDS == 32u && MARBLE_NET_REPORT_TOTAL_WORDS == 40u);
    /* Embedded-IPA SDX70 legitimately reports dl_bytes=63 with ul_bytes=2048 on single-datagram QMAP */
    {
        QmDataFormat fmt;
        memset(&fmt, 0, sizeof(fmt));
        fmt.present = 0x1efu;
        fmt.link = CBD_LLP_RAW_IP;
        fmt.ul = CBD_DAP_QMAP;
        fmt.dl = CBD_DAP_QMAP;
        fmt.dl_count = 1u;
        fmt.dl_bytes = 63u;
        fmt.ul_count = 1u;
        fmt.ul_bytes = 2048u;
        CHECK(marble_wda_rx_limits(&fmt) == 1);
        fmt.dl_bytes = 0u;
        CHECK(marble_wda_rx_limits(&fmt) == 0);
        fmt.dl_bytes = 63u;
        fmt.ul_bytes = 1500u;
        CHECK(marble_wda_rx_limits(&fmt) == 0);
    }
    /* Defer DPM/WDA while IPA INIT_DRIVER is in flight (stages 1..4) */
    CHECK(xigua_baseband_data_ipa_action(1u, 3, 0u, 0u, 0u, 0u) == 0u);
    CHECK(xigua_baseband_data_ipa_action(1u, 4, 0u, 0u, 0u, 0u) == 0u);
    /* Start DPM/WDA once native_ipa_init[17] == 1 */
    CHECK(xigua_baseband_data_ipa_action(1u, 5, 1u, 0u, 0u, 0u) == 1u);
    /* If a premature pre-IPA DPM/WDA already finished (63 B), auto-retire and re-run on 0 -> 1 */
    CHECK(xigua_baseband_data_ipa_action(1u, 5, 1u, 1u, 1u, 0u) == 2u);
    /* Once re-run with IPA complete, do not re-trigger */
    CHECK(xigua_baseband_data_ipa_action(1u, 5, 1u, 1u, 1u, 1u) == 0u);
    /* Safe fallback on non-IPA boards or if IPA init was skipped/failed */
    CHECK(xigua_baseband_data_ipa_action(0u, 0, 0u, 0u, 0u, 0u) == 1u);
    CHECK(xigua_baseband_data_ipa_action(1u, 0, 0u, 0u, 0u, 0u) == 1u);
    CHECK(xigua_baseband_data_ipa_action(1u, 5, 0u, 0u, 0u, 0u) == 1u);

    /* 2. QRTR radioPeers[0..3] population (DMS=2, UIM=11, NAS=3, WDS=1), DEL_SERVER cleanup & IMS DCM gate */
    struct qrtr_state q;
    struct FakeRadioTestCtx rctx;
    memset(&rctx, 0, sizeof(rctx));
    qrtr_init(&q, QRTR_LOCAL_NODE, NULL, fake_qrtr_new_server, &rctx);
    qrtr_set_del_server_handler(&q, fake_qrtr_del_server);

    rctx.dcm_announced = 1u;
    fake_update_dcm(&rctx);
    CHECK(rctx.dcm_ready == 0u); /* Must stay 0 until WDS peer is known */

    uint8_t pkt[QRTR_HDR_LEN + QRTR_CTRL_LEN];
    const uint32_t svcs[4]  = { 2u, 11u, 3u, 1u };
    const uint32_t ports[4] = { 100u, 101u, 102u, 103u };
    for (unsigned i = 0; i < 4u; ++i) {
        build_qrtr_ctrl_pkt(pkt, QRTR_TYPE_NEW_SERVER, svcs[i], 1u, 7u, ports[i]);
        qrtr_receive(&q, pkt, sizeof(pkt));
        CHECK(rctx.peer_node[i] == 7u && rctx.peer_port[i] == ports[i]);
    }
    CHECK(rctx.dcm_ready == 1u); /* IMS DCM announced AND WDS peer known -> dcm[1] == 1 */

    /* DEL_SERVER for WDS clears radioPeers[3] and drops dcm[1] back to 0 */
    build_qrtr_ctrl_pkt(pkt, QRTR_TYPE_DEL_SERVER, 1u, 1u, 7u, 103u);
    qrtr_receive(&q, pkt, sizeof(pkt));
    CHECK(rctx.del_count == 1u && rctx.peer_port[3] == 0u && rctx.dcm_ready == 0u);

    /* SM8550 MPSS QRTR node == 0 regression test: local_node=1, remote node=0 must be accepted */
    struct qrtr_state q0;
    struct FakeRadioTestCtx rctx0;
    memset(&rctx0, 0, sizeof(rctx0));
    qrtr_init(&q0, QRTR_LOCAL_NODE, NULL, fake_qrtr_new_server, &rctx0);
    qrtr_set_del_server_handler(&q0, fake_qrtr_del_server);
    rctx0.dcm_announced = 1u;
    for (unsigned i = 0; i < 4u; ++i) {
        build_qrtr_ctrl_pkt(pkt, QRTR_TYPE_NEW_SERVER, svcs[i], 1u, 0u, ports[i]);
        qrtr_receive(&q0, pkt, sizeof(pkt));
        CHECK(q0.remote_node_known == 1 && q0.remote_node == 0u);
        CHECK(rctx0.peer_node[i] == 0u && rctx0.peer_port[i] == ports[i]);
    }
    CHECK(rctx0.dcm_ready == 1u);
    build_qrtr_ctrl_pkt(pkt, QRTR_TYPE_DEL_SERVER, 1u, 1u, 0u, 103u);
    qrtr_receive(&q0, pkt, sizeof(pkt));
    CHECK(rctx0.del_count == 1u && rctx0.peer_port[3] == 0u && rctx0.dcm_ready == 0u);

    if (!failures) printf("PASS Multi-Service Bootstage Sync (0<->3) & QRTR radioPeers / IMS DCM Gate\n");
}

/* ------------------------------------------------------------------ 4. APPS SMMU 4K (SID 0x4a0) */
struct FakeSmmu {
    uint32_t regs[0x40000 / 4u];
    unsigned lock_count, unlock_count;
};
static uint32_t fake_smmu_rd(void *ctx, uint32_t off) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    return off < sizeof(s->regs) ? s->regs[off / 4u] : 0u;
}
static void fake_smmu_wr(void *ctx, uint32_t off, uint32_t val) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    if (off < sizeof(s->regs)) s->regs[off / 4u] = val;
}
static bool fake_smmu_lock(void *ctx) { ((struct FakeSmmu *)ctx)->lock_count++; return true; }
static void fake_smmu_unlock(void *ctx) { ((struct FakeSmmu *)ctx)->unlock_count++; }

static int fake_smmu4k_rd32(void *ctx, size_t off, uint32_t *val) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    if ((off & 3u) || off + 4u > sizeof(s->regs)) return 1;
    *val = s->regs[off / 4u];
    return 0;
}
static int fake_smmu4k_rd64(void *ctx, size_t off, uint64_t *val) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    if ((off & 7u) || off + 8u > sizeof(s->regs)) return 1;
    *val = (uint64_t)s->regs[off / 4u] | ((uint64_t)s->regs[off / 4u + 1u] << 32);
    return 0;
}
static int fake_smmu4k_wr32(void *ctx, size_t off, uint32_t val) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    if ((off & 3u) || off + 4u > sizeof(s->regs)) return 1;
    /* Emulate W1C FSR at cb+0x58 and TLBSTATUS=0 (sync complete) at cb+0x7f4 */
    if ((off & 0xfffu) == 0x58u) s->regs[off / 4u] &= ~val;
    else s->regs[off / 4u] = val;
    return 0;
}
static int fake_smmu4k_wr64(void *ctx, size_t off, uint64_t val) {
    struct FakeSmmu *s = (struct FakeSmmu *)ctx;
    if ((off & 7u) || off + 8u > sizeof(s->regs)) return 1;
    s->regs[off / 4u] = (uint32_t)val;
    s->regs[off / 4u + 1u] = (uint32_t)(val >> 32);
    return 0;
}
static int fake_smmu4k_barrier(void *ctx) { (void)ctx; return 0; }

static void test_smmu_4k_sid_0x4a0(void)
{
    /* Verify high-DRAM fuxi PA (0x8c0004000+) works with 36-bit and 40-bit OAS */
    ArmSmmu4KRange ranges[3];
    const uint64_t fuxi_pa = 0x8d4000000ull; /* 36-bit high DRAM on 12 GB SM8550 */
    CHECK(qcom_ipa_v55_ap_ranges(ranges, QCOM_IPA_V55_SID_AP, 36u, fuxi_pa, MwArena, 0x10000u, QCOM_IPA_V55_SMEM_SIZE) == 0);
    CHECK(ranges[0].iova == QCOM_IPA_V55_IMEM_ADDR && ranges[0].physical == QCOM_IPA_V55_IMEM_ADDR && ranges[0].bytes == 0x2000u);
    CHECK(0x146a9080u >= ranges[0].iova && 0x146a9080u < ranges[0].iova + ranges[0].bytes);
    CHECK(ranges[1].iova == 0x20000000u && ranges[1].physical == fuxi_pa && ranges[1].bytes == MwArena);
    CHECK(ranges[2].iova == QCOM_IPA_V55_SMEM_BASE + 0x10000u && ranges[2].bytes == QCOM_IPA_V55_SMEM_SIZE);

    /* Reject uC SID 0x4a2 and reject PA >= (1 << 36) under 36-bit OAS, allow under 40-bit OAS */
    ArmSmmu4KRange ranges40[3];
    CHECK(qcom_ipa_v55_ap_ranges(ranges40, QCOM_IPA_V55_SID_UC, 36u, fuxi_pa, MwArena, 0x10000u, QCOM_IPA_V55_SMEM_SIZE) != 0);
    CHECK(qcom_ipa_v55_ap_ranges(ranges40, QCOM_IPA_V55_SID_AP, 36u, 0x1000000000ull, MwArena, 0x10000u, QCOM_IPA_V55_SMEM_SIZE) != 0);
    CHECK(qcom_ipa_v55_ap_ranges(ranges40, QCOM_IPA_V55_SID_AP, 40u, 0x1000000000ull, MwArena, 0x10000u, QCOM_IPA_V55_SMEM_SIZE) == 0);

    /* Build real 4 KiB SMMU stage-1 page tables for both 36-bit fuxi high-DRAM PA and 40-bit PA */
    const size_t pt_pages = 16u;
    uint64_t *pt_mem = (uint64_t *)calloc(pt_pages * 512u, sizeof(uint64_t));
    CHECK(pt_mem != NULL);
    ArmSmmu4KConfig cfg = { 32u, 36u, fuxi_pa + MwArena, (size_t)(MwArena / 4096u) + 32u };
    ArmSmmu4KResult res;
    memset(&res, 0, sizeof(res));
    CHECK(ArmSmmu4KBuild(&cfg, ranges, 3u, pt_mem, pt_pages, &res) == ArmSmmu4KSuccess);
    CHECK(res.table_pages > 0u && res.table_pages <= pt_pages && res.leaf_pages == (MwArena + 0x2000u + QCOM_IPA_V55_SMEM_SIZE) / 4096u);

    ArmSmmu4KConfig cfg40 = { 32u, 40u, 0x1000000000ull + MwArena, (size_t)(MwArena / 4096u) + 32u };
    CHECK(ArmSmmu4KBuild(&cfg40, ranges40, 3u, pt_mem, pt_pages, &res) == ArmSmmu4KSuccess);
    CHECK(res.table_pages > 0u && res.table_pages <= pt_pages);

    /* Test APPS SMMU dynamic context bank picker + lock serialization + uC 0x4a2 rejection */
    struct FakeSmmu *fs = (struct FakeSmmu *)calloc(1, sizeof(*fs));
    CHECK(fs != NULL);
    fs->regs[0x00 / 4u] = (1u << 10);                        /* SCR0: USFCFG=1, CLIENTPD=0 */
    fs->regs[0x20 / 4u] = (1u << 30) | (1u << 27) | 16u;     /* IDR0: S1TS, SMS, 16 SMRs */
    fs->regs[0x24 / 4u] = (3u << 28) | 8u;                   /* IDR1: 16 pages, 8 CBs */
    fs->regs[0x28 / 4u] = (1u << 12) | (2u << 4) | 2u;       /* IDR2: PTFSv8_4KB, OAS=40b, IAS=40b */
    CHECK(qcom_apps_smmu_oas_bits(fs->regs[0x28 / 4u]) == 40u);

    struct qcom_apps_smmu_io io = { fs, fake_smmu_rd, fake_smmu_wr, fake_smmu_lock, fake_smmu_unlock, NULL, 0, 0 };
    struct qcom_apps_smmu_domain dom;
    const uint16_t bad_uc = QCOM_IPA_V55_SID_UC;
    CHECK(qcom_apps_smmu_pick(&io, &bad_uc, NULL, 1u, &dom) < 0);

    const uint16_t good_ap = QCOM_IPA_V55_SID_AP;
    CHECK(qcom_apps_smmu_pick(&io, &good_ap, NULL, 1u, &dom) == 0);
    CHECK(dom.bank == 1u && dom.asid == 1u && fs->lock_count == 1u && fs->unlock_count == 1u);

    /* Verify ArmSmmu4KProgramDisabledContext programs CB (TCR2 at +0x10, TCR at +0x30, FSR clear) & Observe succeeds */
    ArmSmmu4KContextConfig ctx_cfg;
    memset(&ctx_cfg, 0, sizeof(ctx_cfg));
    ctx_cfg.lower = &cfg40;
    ctx_cfg.lower_tables = &res;
    ctx_cfg.id0 = dom.id0;
    ctx_cfg.id2 = dom.id2;
    ctx_cfg.asid = dom.asid;
    const ArmSmmu4KIo prog_io = {
        fs, sizeof(fs->regs),
        fake_smmu4k_rd32, fake_smmu4k_rd64, fake_smmu4k_wr32, fake_smmu4k_wr64, fake_smmu4k_barrier
    };
    ArmSmmu4KProgramResult prog_res;
    memset(&prog_res, 0, sizeof(prog_res));
    CHECK(ArmSmmu4KProgramDisabledContext(&prog_io, dom.bank, &ctx_cfg, 100u, &prog_res) == ArmSmmu4KSuccess);
    CHECK(prog_res.phase == 5u && prog_res.enabled == 1u && prog_res.tlb_synchronized == 1u);
    CHECK(ArmSmmu4KObserveOwnedContext(&prog_io, dom.bank, &ctx_cfg, &prog_res) == ArmSmmu4KSuccess);

    CHECK(qcom_apps_smmu_route(&io, &dom) == 0 && dom.routed);
    CHECK(fs->lock_count == 2u && fs->unlock_count == 2u);
    CHECK(fs->regs[0x800 / 4u] == ((1u << 31) | QCOM_IPA_V55_SID_AP));
    qcom_apps_smmu_unroute(&io, &dom);
    CHECK(!dom.routed && fs->lock_count == 3u && fs->unlock_count == 3u);

    free(fs);
    free(pt_mem);
    if (!failures) printf("PASS APPS SMMU 4K (SID 0x4a0, uC 0x4a2 guard, 36/40-bit PA, lock)\n");
}

/* ------------------------------------------------------------------ 5. QMAPv5 mux split */
static void test_qmap_mux_split(void)
{
    uint8_t ip4[20];
    memset(ip4, 0, sizeof(ip4));
    ip4[0] = 0x45; ip4[3] = 20;
    CHECK(qm_ip_packet_family(ip4, sizeof(ip4)) == 4u);

    uint8_t ip6[48];
    memset(ip6, 0, sizeof(ip6));
    ip6[0] = 0x60; ip6[5] = 8;
    CHECK(qm_ip_packet_family(ip6, sizeof(ip6)) == 6u);

    /* Ordinary TX accepts mux 1..4 only (rejects mux 0, 5, 6) */
    uint8_t qmap[128];
    CHECK(qm_qmap_encode(0, ip4, sizeof(ip4), qmap, sizeof(qmap)) == 0u);
    CHECK(qm_qmap_encode(5, ip6, sizeof(ip6), qmap, sizeof(qmap)) == 0u);
    CHECK(qm_qmap_encode(6, ip6, sizeof(ip6), qmap, sizeof(qmap)) == 0u);
    const size_t enc = qm_qmap_encode(1, ip4, sizeof(ip4), qmap, sizeof(qmap));
    CHECK(enc == 24u);

    /* Aggregated RX with mux 1 (pdp_ip0) + mux 5 (IMS SIM 1) + mux 6 (IMS SIM 2) */
    uint8_t agg[256];
    size_t pos = 0;
    memcpy(agg + pos, qmap, enc); pos += enc;
    pos += cim_egress(agg + pos, (uint32_t)(sizeof(agg) - pos), ip6, sizeof(ip6), 5u, 0u);
    pos += cim_egress(agg + pos, (uint32_t)(sizeof(agg) - pos), ip6, sizeof(ip6), 6u, 0u);

    size_t off = 0;
    struct QmQmapFrame f;
    CHECK(qm_qmap_next(agg, pos, &off, &f) == 0 && f.mux == 1u && f.family == 4u && f.bytes == 20u);
    CHECK(qm_qmap_next(agg, pos, &off, &f) == 0 && f.mux == 5u && f.family == 6u && f.bytes == 48u);
    CHECK(qm_qmap_next(agg, pos, &off, &f) == 0 && f.mux == 6u && f.family == 6u && f.bytes == 48u);
    CHECK(qm_qmap_next(agg, pos, &off, &f) == QmQmapDone);

    if (!failures) printf("PASS QMAPv5 Framing & Mux Split (1..4 PDP vs 5..6 IMS)\n");
}

/* ------------------------------------------------------------------ 6. SM8550 Transport */
struct FakeRmtfsCtx { uint8_t disk[4096]; uint8_t shared[4096]; };
static int fake_rmtfs_open(void *c, const char *p, uint32_t *fid, uint32_t *sec) {
    (void)c;
    if (strcmp(p, "/boot/modem_fs1") != 0) return -1;
    *fid = 1u; *sec = 8u; return 0;
}
static int fake_rmtfs_read(void *c, uint32_t fid, uint32_t sec, uint32_t cnt, uint64_t pa, void *va) {
    struct FakeRmtfsCtx *r = (struct FakeRmtfsCtx *)c;
    (void)pa;
    if (fid != 1u || sec + cnt > 8u || !va) return -1;
    memcpy(va, r->disk + sec * 512u, cnt * 512u);
    return 0;
}

static void test_sm8550_transport(void)
{
    /* PAS order: 0x26 DTB -> 4 MPSS -> 0x0f IPA */
    CHECK(fuxi_modem_pas_id(FuxiModemPasImageDtb) == 0x26u);
    CHECK(fuxi_modem_pas_id(FuxiModemPasImageModem) == 4u);
    CHECK(fuxi_modem_pas_id(FuxiModemPasImageIpa) == 0x0fu);
    CHECK(QCOM_SDX70_IPCRTR_INTENT_SIZE == 17408u && QCOM_SDX70_IPCRTR_INTENT_COUNT == 10u);
    CHECK(QCOM_SDX70_TX_QUEUE_SLOTS == 64u && QRTR_MAX_PACKET == 17408u);

    /* Low-meta 0x81480000 non-overlap with all SM8550 reserved regions */
    for (unsigned i = 0; i < FUXI_MODEM_LOW_META_FORBIDDEN_COUNT; ++i) {
        struct FuxiModemLowMetaRange r = fuxi_modem_low_meta_forbidden(i);
        CHECK(!fuxi_modem_low_meta_overlaps(FUXI_MODEM_LOW_META_BASE, FUXI_MODEM_LOW_META_SPAN, r.base, r.size));
    }

    /* MP_ASSIGN 2-owner HLOS + MSS_MSA for RMTFS 0x9c900000 */
    uint8_t blk[256];
    memset(blk, 0, sizeof(blk));
    const uint32_t src[1] = { FUXI_MODEM_VMID_HLOS };
    const uint32_t dst[2] = { FUXI_MODEM_VMID_HLOS, FUXI_MODEM_VMID_MSS_MSA };
    const uint32_t prm[2] = { FUXI_MODEM_PERM_RW, FUXI_MODEM_PERM_RW };
    fuxi_modem_assign_write_block_many(blk, QCOM_RMTFS_DEFAULT_PHYS, QCOM_RMTFS_DEFAULT_SIZE, src, 1u, dst, prm, 2u);
    CHECK(blk[0] == FUXI_MODEM_VMID_HLOS);
    CHECK(blk[fuxi_modem_assign_perm_offset(1u, 2u) + 24u] == FUXI_MODEM_VMID_MSS_MSA);

    /* ServReg Locator GET_DOMAIN_LIST for gps/gps_service */
    uint8_t sr_req[32] = { 0, 1, 0, 0x21, 0, 16, 0, 1, 13, 0 };
    memcpy(sr_req + 10, "gps/gps_service", 15);
    sr_req[5] = 18; sr_req[8] = 15;
    uint8_t sr_rsp[256];
    uint32_t sr_len = 0, sr_found = 0;
    CHECK(qcom_servreg_serve(sr_req, 25u, sr_rsp, sizeof(sr_rsp), &sr_len, &sr_found) == 1);
    CHECK(sr_found == 1u && sr_len > 20u);

    /* RMTFS OPEN + ALLOC_BUFF */
    struct FakeRmtfsCtx rctx;
    memset(&rctx, 0, sizeof(rctx));
    rctx.disk[0] = 0x5au;
    struct qcom_sdx70_rmtfs_ops rops;
    memset(&rops, 0, sizeof(rops));
    rops.context = &rctx;
    rops.shared_phys = QCOM_RMTFS_DEFAULT_PHYS;
    rops.shared_size = sizeof(rctx.shared);
    rops.shared_virt = rctx.shared;
    rops.open_file = fake_rmtfs_open;
    rops.read_sectors = fake_rmtfs_read;
    struct qcom_rmtfs_state rst;
    qcom_rmtfs_init(&rst, &rops);
    uint8_t ropen[32] = { 0, 1, 0, 1, 0, 18, 0, 1, 15, 0 };
    memcpy(ropen + 10, "/boot/modem_fs1", 15);
    uint8_t rrsp[128];
    CHECK(qcom_rmtfs_serve(&rst, ropen, 25u, rrsp, sizeof(rrsp)) > 14u && rst.opens == 1u);

    /* TFTP path sanitization & traversal rejection */
    char rel[64];
    int rw = 0;
    CHECK(qcom_tftp_sanitize_path("/readonly/image/modem_pr/mcfg.mbn", rel, sizeof(rel), &rw) == 1);
    CHECK(rw == 0 && strcmp(rel, "image/modem_pr/mcfg.mbn") == 0);
    CHECK(qcom_tftp_sanitize_path("/readwrite/nv/item", rel, sizeof(rel), &rw) == 1 && rw == 1);
    CHECK(qcom_tftp_sanitize_path("/readonly/../etc/passwd", rel, sizeof(rel), &rw) == 0);
    CHECK(qcom_tftp_sanitize_path("/other/file", rel, sizeof(rel), &rw) == 0);

    if (!failures) printf("PASS SM8550 Transport (PAS, MP_ASSIGN, LowMeta, ServReg, RMTFS, TFTP)\n");
}

/* ------------------------------------------------------------------ 7. NAS PLMN & AP-IMS */
static void test_nas_plmn_and_ims_pref(void)
{
    uint8_t ind[128] = { 4, 0, 0, 0x4e, 0, 0, 0 };
    uint32_t w = 7;
    const uint8_t srv_ok[3] = { 2, 2, 0 };
    w += cbd_tlv(ind + w, sizeof ind - w, 0x4c, srv_ok, 3);
    uint8_t nr[26] = { 0 };
    nr[19] = 1; memcpy(nr + 20, "310410", 6);
    w += cbd_tlv(ind + w, sizeof ind - w, 0x4d, nr, sizeof nr);
    cbd_wr16(ind + 5, w - 7);

    uint16_t mcc = 0, mnc = 0; uint8_t pcs = 0;
    CHECK(xigua_nas_extract_plmn(ind, w, &mcc, &mnc, &pcs));
    CHECK(mcc == 310u && mnc == 410u && pcs == 1u);

    const uint8_t ip6[16] = { 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    uint8_t dad[32];
    CHECK(xigua_wds_build_dad_complete_ind(ip6, 64, dad, sizeof dad) == 27u);

    /* NAS 0x00a1 IMS call state parser */
    uint8_t cs[32] = { 0, 1, 0, 0xa1, 0x00, 0, 0 };
    uint32_t cw = 7;
    const uint8_t cstatus[4] = { 1, 0, 0, 0 };
    const uint8_t ctype[8] = { 1, 0, 0, 0, 0, 0, 0, 0 };
    cw += cbd_tlv(cs + cw, sizeof cs - cw, 0x01, cstatus, 4);
    cw += cbd_tlv(cs + cw, sizeof cs - cw, 0x10, ctype, 8);
    cbd_wr16(cs + 5, cw - 7);
    uint32_t out_st = 0; uint64_t out_ty = 0;
    CHECK(xigua_nas_call_state_parse(cs, cw, &out_st, &out_ty) && out_st == 1u && out_ty == 1ull);

    if (!failures) printf("PASS NAS PLMN (0x0044->0x0040), AP-IMS, DAD, NAS 0x00a1\n");
}

/* ------------------------------------------------------------------ 7b. No-SIM (CARD_STATE_ABSENT) & Cellular Settings */
static void test_no_sim_absent_and_cellular_settings(void)
{
    /* 1. Multi-service bootstage reaches stage 3 cleanly with 0 SIMs under ONLINE (0), LPM (1), or OFFLINE (3) */
    CHECK(xigua_baseband_firmware_bootstage(1u, 1ull, 1ull, 1000u, 11000u, 1u, 0u) == 3u);
    CHECK(xigua_baseband_firmware_bootstage(1u, 1ull, 1ull, 1000u, 11000u, 1u, 1u) == 3u);
    CHECK(xigua_baseband_firmware_bootstage(1u, 1ull, 1ull, 1000u, 11000u, 1u, 3u) == 3u);
    /* Resetting/shutdown/LPM-persistent modes stay 0 until woken */
    CHECK(xigua_baseband_firmware_bootstage(1u, 1ull, 1ull, 1000u, 11000u, 1u, 4u) == 0u);
    CHECK(xigua_baseband_firmware_bootstage(1u, 1ull, 1ull, 1000u, 11000u, 1u, 5u) == 0u);

    /* 2. UIM GET_SLOT_STATUS (0x47) with 2 physically ABSENT removable slots (no eUICC) */
    uint8_t uim47[64];
    memset(uim47, 0, sizeof(uim47));
    uim47[0] = CBQ_QMI_RESPONSE; cbd_wr16(uim47 + 1, 1u); cbd_wr16(uim47 + 3, CBE_UIM_GET_SLOT_STATUS);
    uint32_t w = 7u;
    const uint8_t ok_res[4] = { 0, 0, 0, 0 };
    w += cbd_tlv(uim47 + w, sizeof(uim47) - w, 0x02u, ok_res, 4u);
    uint8_t slot_tlv[1 + 2 * 10];
    memset(slot_tlv, 0, sizeof(slot_tlv));
    slot_tlv[0] = 2u; /* 2 physical slots */
    /* Slot 0: card_state=1 (ABSENT), slot_state=1 (ACTIVE), logical=1, iccid_len=0 */
    cbd_wr32(slot_tlv + 1u + 0u, 1u); cbd_wr32(slot_tlv + 1u + 4u, 1u); slot_tlv[1u + 8u] = 1u; slot_tlv[1u + 9u] = 0u;
    /* Slot 1: card_state=1 (ABSENT), slot_state=1 (ACTIVE), logical=2, iccid_len=0 */
    cbd_wr32(slot_tlv + 11u + 0u, 1u); cbd_wr32(slot_tlv + 11u + 4u, 1u); slot_tlv[11u + 8u] = 2u; slot_tlv[11u + 9u] = 0u;
    w += cbd_tlv(uim47 + w, sizeof(uim47) - w, 0x10u, slot_tlv, sizeof(slot_tlv));
    cbd_wr16(uim47 + 5, w - 7u);

    struct cbe_slots esim_slots;
    CHECK(cbe_parse_slots(&esim_slots, uim47, w) == 1);
    CHECK(esim_slots.known == 1u && esim_slots.count == 2u && esim_slots.euicc == 0u &&
          esim_slots.present[0] == 0u && esim_slots.present[1] == 0u);

    /* 3. UIM GET_CARD_STATUS (0x2f) with 2 ABSENT logical cards (CARD_STATE_ABSENT=0) */
    uint8_t uim2f[96];
    memset(uim2f, 0, sizeof(uim2f));
    uim2f[0] = CBQ_QMI_RESPONSE; cbd_wr16(uim2f + 1, 2u); cbd_wr16(uim2f + 3, CBE_UIM_GET_CARD_STATUS);
    uint32_t w2f = 7u;
    w2f += cbd_tlv(uim2f + w2f, sizeof(uim2f) - w2f, 0x02u, ok_res, 4u);
    uint8_t card_tlv[9 + 2 * 6];
    memset(card_tlv, 0, sizeof(card_tlv));
    /* 4 provisioning indices = 0xffff (unprovisioned) */
    for (unsigned i = 0; i < 8u; ++i) card_tlv[i] = 0xffu;
    card_tlv[8] = 2u; /* 2 cards */
    /* Card 0: card_state=0 (ABSENT), upin_state=0, upin_retries=0, upuk_retries=0, error=0, num_apps=0 */
    /* Card 1: card_state=0 (ABSENT), ... */
    w2f += cbd_tlv(uim2f + w2f, sizeof(uim2f) - w2f, 0x10u, card_tlv, sizeof(card_tlv));
    cbd_wr16(uim2f + 5, w2f - 7u);

    uint32_t uim_vals[5] = { 0 };
    CHECK(marble_radio_decode(1u, 2u, uim2f, w2f, uim_vals) == 0);
    CHECK(uim_vals[0] == 2u && uim_vals[1] == 0u && uim_vals[3] == 0u && uim_vals[4] == 0xffffu);

    QmStatus uim_st;
    MarbleUsimView usim_view;
    memset(&uim_st, 0, sizeof(uim_st));
    memset(&usim_view, 0, sizeof(usim_view));
    CHECK(marble_uim_view(uim2f, w2f, &uim_st, &usim_view) == 1);
    CHECK(uim_st.cards == 2u && uim_st.card_state[0] == 0u && uim_st.card_state[1] == 0u);
    CHECK(usim_view.count[0] == 0u && usim_view.count[1] == 0u);
    /* Bounded 2-poll 0-SIM readiness: never permanently waits for a SIM card */
    CHECK(xigua_modem_uim_any_ready(&uim_st, 1u) == 0);
    CHECK(xigua_modem_uim_any_ready(&uim_st, 2u) == 1);
    CHECK(xigua_modem_uim_secondary_ready(&uim_st) == 0);

    /* Never force radio ONLINE autonomously when no SIM is inserted */
    volatile int32_t dms_off[8] = { 1, 1, 0, 3, -1, -1, 0, 0 };
    volatile int32_t uim_abs[8] = { 1, 1, 0, 2, 0, 0, 0, 0xffff };
    CHECK(marble_radio_can_online(dms_off, uim_abs) == 0);

    /* cbe_card_status_fix appends TLV 0x21={0,0} (no eUICC) while preserving CARD_STATE_ABSENT */
    struct cbe esim;
    uint8_t esim_in[512], esim_resp[512];
    cbe_init(&esim, esim_in, sizeof(esim_in), esim_resp, sizeof(esim_resp));
    esim.slots = esim_slots;
    uint8_t uim2f_fixed[128];
    const uint32_t fixed_len = cbe_card_status_fix(&esim, CBE_SVC_UIM, uim2f, w2f, uim2f_fixed, sizeof(uim2f_fixed));
    CHECK(fixed_len == w2f + 5u);
    uint32_t cap_len = 0;
    const uint8_t *caps_tlv = cbd_find(uim2f_fixed, fixed_len, CBE_UIM_CAPABILITY_TLV, &cap_len);
    CHECK(caps_tlv && cap_len == 2u && caps_tlv[0] == CBE_CAP_NONE && caps_tlv[1] == CBE_CAP_NONE);

    /* 4. BSP Activation (0xb00c) with 0 SIMs: activated (0x01=0), DSDS allowed, NO ICCID/0x4f/0x50/0x51 -> No Service/No SIM */
    uint8_t act_tlvs[CBD_ACTIVATION_DUAL_TLVS];
    const uint32_t act_len = cbd_activation_state_dual(act_tlvs, sizeof(act_tlvs), 0, NULL, NULL, 0, NULL, NULL, 0, 0);
    CHECK(act_len > 0u);
    uint8_t act_sdu[CBD_ACTIVATION_DUAL_TLVS + 16];
    act_sdu[0] = CBQ_QMI_INDICATION; cbd_wr16(act_sdu + 1, 0u);
    cbd_wr16(act_sdu + 3, CBD_BSP_ACTIVATION_REGISTER); cbd_wr16(act_sdu + 5, act_len);
    memcpy(act_sdu + 7, act_tlvs, act_len);
    uint32_t flen = 0;
    const uint8_t *f01 = cbd_find(act_sdu, 7u + act_len, 0x01u, &flen);
    CHECK(f01 && flen == 1u && f01[0] == CBD_ACTIVATED);
    CHECK(!cbd_find(act_sdu, 7u + act_len, 0x4fu, &flen));
    CHECK(!cbd_find(act_sdu, 7u + act_len, 0x50u, &flen));
    CHECK(!cbd_find(act_sdu, 7u + act_len, 0x51u, &flen));
    CHECK(!cbd_find(act_sdu, 7u + act_len, 0x42u, &flen));
    CHECK(!cbd_find(act_sdu, 7u + act_len, 0x46u, &flen));
    const uint8_t *f56 = cbd_find(act_sdu, 7u + act_len, 0x56u, &flen);
    const uint8_t *f57 = cbd_find(act_sdu, 7u + act_len, 0x57u, &flen);
    CHECK(f56 && f56[0] == CBD_ACCEPTED && f57 && f57[0] == CBD_ACCEPTED);

    /* BSP 0xb001 Chip Info returns Mav23 chip ID & serial immediately */
    uint8_t chip_tlvs[16];
    CHECK(cbd_bsp_chip_info(CBS_CHIP_ID, CBS_SERIAL, chip_tlvs, sizeof(chip_tlvs)) == 11u);

    /* 5. VINYL (eSIM) queries on No-SIM / No-eUICC return immediate clean responses (zero hang!) */
    uint8_t vout[256];
    /* VINYL 0x1000 GET_CSN -> immediate 0x0204 NOCAPABLE_UICC so VinylQMICommandDriver enters Ready */
    uint8_t v_csn[16] = { 0, 1, 0, 0x00, 0x10, 9, 0, 0x02, 6, 0, CBE_VINYL_GET_CSN, 0, 0, 0, 0, 1 };
    const uint32_t v_csn_len = cbe_host(&esim, 0u, 1u, v_csn, sizeof(v_csn), vout, sizeof(vout), 1000u);
    CHECK(v_csn_len > CBQ_HDR + 7u && cbd_error(vout + CBQ_HDR, v_csn_len - CBQ_HDR) == CBE_ERR_VINYL_NOCAPABLE_UICC);

    /* VINYL 0x1005 TAPE_CAPS -> immediate success response */
    uint8_t v_caps[15] = { 0, 2, 0, 0x05, 0x10, 8, 0, 0x01, 5, 0, 1, 0, 0, 0, 0 };
    const uint32_t v_caps_len = cbe_host(&esim, 0u, 1u, v_caps, sizeof(v_caps), vout, sizeof(vout), 1000u);
    CHECK(v_caps_len > CBQ_HDR + 7u && cbd_error(vout + CBQ_HDR, v_caps_len - CBQ_HDR) == 0u);

    /* VINYL 0x1004 TAPE_EID without eUICC -> deferred job fails on next tick with CBE_R_NO_EUICC -> immediate error reply */
    uint8_t v_eid[15] = { 0, 3, 0, 0x04, 0x10, 8, 0, 0x01, 5, 0, 2, 0, 0, 0, 1 };
    CHECK(cbe_host(&esim, 0u, 1u, v_eid, sizeof(v_eid), vout, sizeof(vout), 1000u) == CBE_DEFERRED);
    cbe_tick(&esim, 1001u);
    uint8_t out_ch = 99u;
    const uint32_t v_eid_len = cbe_output(&esim, &out_ch, vout, sizeof(vout));
    CHECK(v_eid_len > CBQ_HDR + 7u && out_ch == 0u &&
          cbd_error(vout + CBQ_HDR, v_eid_len - CBQ_HDR) == CBE_ERR_INTERNAL);

    /* 6. AppleBaseband board control selectors (cbc_call) return immediately without blocking */
    struct cbc_state ctl;
    cbc_init(&ctl);
    uint64_t in_args[2] = { 1ull, 0ull }, out_args[2] = { 0 };
    uint32_t nout = 1u;
    CHECK(cbc_call(&ctl, CBC_GET_RESET, NULL, 0u, out_args, &nout) == CBC_OK && nout == 1u && out_args[0] == 0ull);
    nout = 1u;
    CHECK(cbc_call(&ctl, CBC_GET_PMU_EXTON, NULL, 0u, out_args, &nout) == CBC_OK && out_args[0] == 1ull);
    nout = 0u;
    in_args[0] = 3ull;
    CHECK(cbc_call(&ctl, CBC_SET_BASEBAND_STATE, in_args, 1u, out_args, &nout) == CBC_OK);
    nout = 1u;
    CHECK(cbc_call(&ctl, CBC_GET_BASEBAND_STATE, NULL, 0u, out_args, &nout) == CBC_OK && out_args[0] == 3ull);
    nout = 1u;
    CHECK(cbc_call(&ctl, CBC_SPMI_RAW_READ, NULL, 0u, out_args, &nout) == CBC_UNSUPPORTED);

    /* 7. QMUX bridge routes all Settings -> Cellular queries cleanly (DMS, UIM, NAS, WDS, BSP, VINYL, MFSE, unknown) */
    struct cbq_bridge br;
    cbq_init(&br);
    const uint32_t modem_svcs[] = { 1u, 2u, 3u, 5u, 9u, 11u, 0x1au, 0x24u, 0x2au, 0x2fu };
    for (unsigned i = 0; i < sizeof(modem_svcs) / sizeof(modem_svcs[0]); ++i)
        CHECK(cbq_server_new(&br, modem_svcs[i], 1u, 7u, 100u + i) == 1);

    uint8_t qout[512];
    const uint8_t cid_svcs[] = { 2u, 11u, 3u, 1u, 0xe2u, 0xe5u, 0x2cu };
    uint8_t cids[sizeof(cid_svcs)];
    for (unsigned i = 0; i < sizeof(cid_svcs); ++i) {
        uint8_t get_cid[CBQ_HDR + CBQ_CTL_HDR + 4] = {
            CBQ_IF_TYPE, 0, 0, 0, 0, 0,
            0, (uint8_t)(i + 1u), 0x22, 0x00, 4, 0,
            0x01, 1, 0, cid_svcs[i]
        };
        cbq_wr16(get_cid + 1, sizeof(get_cid) - 1u);
        const struct cbq_result r = cbq_from_host(&br, 0u, get_cid, sizeof(get_cid), qout, sizeof(qout));
        CHECK(r.kind == CBQ_TO_HOST && r.service == cid_svcs[i] && r.cid >= 1u);
        cids[i] = r.cid;
    }
    /* Absent service 0x77 rejected immediately with CBQ_ERR_INVALID_SERVICE_TYPE (31) */
    uint8_t bad_cid[CBQ_HDR + CBQ_CTL_HDR + 4] = {
        CBQ_IF_TYPE, 0, 0, 0, 0, 0,
        0, 99u, 0x22, 0x00, 4, 0,
        0x01, 1, 0, 0x77u
    };
    cbq_wr16(bad_cid + 1, sizeof(bad_cid) - 1u);
    const struct cbq_result rbad = cbq_from_host(&br, 0u, bad_cid, sizeof(bad_cid), qout, sizeof(qout));
    CHECK(rbad.kind == CBQ_TO_HOST && rbad.len >= CBQ_HDR + CBQ_CTL_HDR + 7u);
    CHECK(cbq_rd16(qout + CBQ_HDR + CBQ_CTL_HDR + 5u) == CBQ_ERR_INVALID_SERVICE_TYPE);

    /* DMS GET_DEVICE_IDS (0x25) -> routes cleanly to modem (CBQ_TO_MODEM) */
    uint8_t dms_ids[CBQ_HDR + CBQ_SDU_HDR] = {
        CBQ_IF_TYPE, 0, 0, 0, 2u, cids[0],
        0, 1, 0, 0x25, 0x00, 0, 0
    };
    cbq_wr16(dms_ids + 1, sizeof(dms_ids) - 1u);
    const struct cbq_result rdms = cbq_from_host(&br, 0u, dms_ids, sizeof(dms_ids), qout, sizeof(qout));
    CHECK(rdms.kind == CBQ_TO_MODEM && rdms.service == 2u && rdms.node == 7u && rdms.port == 101u);

    /* Private BSP / VINYL / MFSE -> CBQ_PRIVATE (never dropped!) */
    uint8_t bsp_req[CBQ_HDR + CBQ_SDU_HDR] = {
        CBQ_IF_TYPE, 0, 0, 0, 0xe2u, cids[4],
        0, 2, 0, 0x01, 0xb0, 0, 0
    };
    cbq_wr16(bsp_req + 1, sizeof(bsp_req) - 1u);
    const struct cbq_result rbsp = cbq_from_host(&br, 0u, bsp_req, sizeof(bsp_req), qout, sizeof(qout));
    CHECK(rbsp.kind == CBQ_PRIVATE && rbsp.service == 0xe2u);
    CHECK(br.dropped == 0u);

    /* Vendor reporting (NAS 0x555b) recognized for immediate local OK */
    const uint8_t nas_555b[7] = { 0, 5, 0, 0x5b, 0x55, 0, 0 };
    CHECK(cbd_vendor_reporting(CBD_SVC_NAS, nas_555b, sizeof(nas_555b)) == 1);

    /* 8. QRTR server table handles 80+ SDX70 MPSS services without dropping late QMI services */
    struct qrtr_state q80;
    qrtr_init(&q80, QRTR_LOCAL_NODE, NULL, NULL, NULL);
    uint8_t pkt[QRTR_HDR_LEN + QRTR_CTRL_LEN];
    for (uint32_t s = 1u; s <= 80u; ++s) {
        build_qrtr_ctrl_pkt(pkt, QRTR_TYPE_NEW_SERVER, s + 0x1000u, 1u, 7u, 200u + s);
        qrtr_receive(&q80, pkt, sizeof(pkt));
    }
    CHECK(q80.servers == 80u && q80.dropped == 0u);
    CHECK(qrtr_lookup(&q80, 0x1050u) == 280u);

#ifdef __cplusplus
    /* 9. C++17 MarbleSimSlots: 0-SIM (CARD_STATE_ABSENT) physical + logical decoding */
    MarbleSockets empty_socks = {};
    CHECK(msResponse(uim47, w, 1u, empty_socks) == 0);
    CHECK(empty_socks.count == 2u && empty_socks.slot[0].presence == 1u && empty_socks.slot[1].presence == 1u);
    const MarbleSimCards empty_cards = msCards(uim_st);
    CHECK(empty_cards.count == 2u && empty_cards.readyMask == 0u);
    CHECK(empty_cards.line[0].state == MsEmpty && empty_cards.line[1].state == MsEmpty);
    CHECK(msSocket(empty_socks, empty_cards, 0u).state == MsEmpty);
    CHECK(msSocket(empty_socks, empty_cards, 1u).state == MsEmpty);
    CHECK(msRoute(empty_socks, empty_cards, 0u) == 0u && msRoute(empty_socks, empty_cards, 1u) == 0u);
    volatile int32_t uim_empty_diag[11] = { 2, 0, 1, 0, 0, 0, -1, -1, 0, -1, -1 };
    CHECK(!msSecondaryOnly(empty_socks, empty_cards, uim_empty_diag, true));
#endif

    if (!failures) printf("PASS No-SIM (CARD_STATE_ABSENT -> No Service) & Cellular Settings Non-Blocking QMI\n");
}

#ifdef __cplusplus
/* ------------------------------------------------------------------ 8. C++ IMS VerifyStop, DSDS, Voice Lease */
static void test_ims_verify_stop_and_dsds_and_voice(void)
{
    /* A. IMS STOP NO_EFFECT (error 26) -> QmWdsSessionVerifyStop -> disconnected release */
    QmWdsSession s = {};
    QmWdsConfig cfg = {};
    cfg.subscription = 1; cfg.endpoint_type = 4; cfg.interface_number = 1;
    cfg.mux_id = 5; cfg.ip_family = 6; cfg.technology_preference = 1;
    cfg.call_type_present = 1; cfg.call_type = 1; cfg.profile_index = 2;
    CHECK(qm_wds_session_begin(&s, &cfg, 10ull, 0x4311u, 3u, 0x100u, 1u, 100u) == 0);
    CHECK(qm_wds_session_require_connected(&s) == 0);

    /* Fast-forward into Active state with handle */
    s.phase = QmWdsSessionActive; s.handle = 0x12345678u; s.ready = true; s.started = true;
    s.bound = 1u; s.connection = 2u; s.pending = false;
    CHECK(qm_wds_session_stop(&s, 10ull, 1u, 200u) == 0 && s.phase == QmWdsSessionStop);
    uint8_t req[64];
    CHECK(qm_wds_session_next(&s, 10ull, 1u, 200u, req, sizeof(req)) > 7u);
    qm_wds_session_sent(&s, 10ull, 1u, 0, 200u);

    /* Modem replies STOP with QMI_ERR_NO_EFFECT (26) -> must enter QmWdsSessionVerifyStop! */
    uint8_t no_eff[14] = { 2, (uint8_t)s.transaction, (uint8_t)(s.transaction >> 8),
                           0x21, 0, 7, 0, 2, 4, 0, 1, 0, 26, 0 };
    CHECK(qm_wds_session_receive(&s, 10ull, 1u, 0x4311u, 3u, 0x100u, no_eff, sizeof(no_eff), 250u) == 0);
    CHECK(s.phase == QmWdsSessionVerifyStop && s.handle == 0x12345678u && !s.uncertain && !s.stopped);

    /* Issue VerifyStop readback via mwds_verify_stop() */
    bool sent_status = false;
    CHECK(mwds_verify_stop(s, 10ull, true, 260u, [&](const uint8_t *p, unsigned n) -> int {
        sent_status = (n == 7u && cbd_rd16(p + 3) == QmWdsStatus);
        return 0;
    }));
    CHECK(sent_status && s.pending && s.message == QmWdsStatus);

    /* Modem confirms packet status = 1 (disconnected) -> handle cleanly retired */
    uint8_t disc[18] = { 2, (uint8_t)s.transaction, (uint8_t)(s.transaction >> 8),
                         0x22, 0, 11, 0, 2, 4, 0, 0, 0, 0, 0, 1, 1, 0, 1 };
    CHECK(qm_wds_session_receive(&s, 10ull, 1u, 0x4311u, 3u, 0x100u, disc, sizeof(disc), 300u) == 0);
    CHECK(s.phase == QmWdsSessionClosed && s.stopped && s.handle == 0u && !s.uncertain);

    /* Also test SIM 2 IMS config on mux 6 */
    QmWdsSession s2 = {};
    cfg.subscription = 2; cfg.mux_id = 6;
    CHECK(qm_wds_session_begin(&s2, &cfg, 10ull, 0x4312u, 3u, 0x100u, 1u, 100u) == 0);

    /* B. DSDS SIM slots (0x2f + 0x47), secondary-only SIM bringup */
    QmStatus u = {};
    u.cards = 2;
    u.provisioning_index[0] = 0xffffu;
    u.provisioning_index[2] = 0x0100u; /* slot 1, app 0 -> GW sub 2 */
    u.card_state[0] = 0; /* empty */
    u.card_state[1] = 1; u.application_count[1] = 1;
    u.application_type[1][0] = 2; u.application_state[1][0] = 7; /* USIM READY */
    const MarbleSimCards cards = msCards(u);
    CHECK(cards.readyMask == 2u);
    MarbleSockets socks = {};
    socks.count = 2;
    socks.slot[0] = { 1, 0, 0 }; /* physically absent */
    socks.slot[1] = { 2, 1, 2 }; /* present, active, logical 2 */
    CHECK(msRoute(socks, cards, 0) == 0u);
    CHECK(msRoute(socks, cards, 1) == 0x202u);
    volatile int32_t uim_diag[11] = { 1, 0, 1, 0, 1, 0, -1, -1, 1, 2, 7 };
    CHECK(msSecondaryOnly(socks, cards, uim_diag, true));

    /* C. Voice call dual-confirmation lease + early media + duplex VSID + ringback */
    CHECK(qcom_sdx70_vsid_for_sub(0) == 0x11c05000u);
    CHECK(qcom_sdx70_vsid_for_sub(1) == 0x11dc5000u);

    marble_call::NativeCall nc = {};
    uint8_t dial[16] = { 0, 7, 0, 0x20, 0, 9, 0, 1, 6, 0, '1', '0', '0', '8', '6', 0 };
    CHECK(nc.request(1ull, 0x101u, 0u, 1u, dial, sizeof(dial), 1000u, 0u));
    uint8_t dial_rsp[18] = { 2, 7, 0, 0x20, 0, 11, 0, 2, 4, 0, 0, 0, 0, 0, 0x10, 1, 0, 1 };
    CHECK(nc.response(0u, 1u, dial_rsp, sizeof(dial_rsp), 1100u) && nc.acknowledged && nc.id == 1u);

    /* Outgoing alerting (state 5) -> early media downlink authorized */
    XiguaVoiceCall board = { 1u, 1u, 5u, 1u, 0u };
    XiguaVoiceCall host  = { 1u, 1u, 5u, 1u, 0u };
    CHECK(nc.downlink(board, host, true));

    /* Connected duplex (state 3) -> full call grant authorized */
    board.state = 3u; host.state = 3u;
    CHECK(nc.select(board, host, true) && nc.connected);

    /* Terminal state (state 8 = END) -> withdraws call cleanly */
    board.state = 8u;
    CHECK(!nc.select(board, host, true) && !nc.connected && !nc.operation);

    /* Local ringback generator produces non-zero tone during burst and silence after 1 s */
    marble_voice::Ringback rb;
    int64_t energy = 0;
    for (unsigned i = 0; i < 4000u; ++i) {
        int32_t smp = rb.sample();
        energy += smp >= 0 ? smp : -smp;
    }
    CHECK(energy > 0);
    rb.frame = 100000u;
    CHECK(rb.sample() == 0);

    if (!failures) printf("PASS C++ IMS VerifyStop, DSDS SimSlots, Voice Lease & Ringback\n");
}
#endif

#include "../commcenter/MarbleSaharaImages.h"

static void test_sahara_chip_and_pk_hash(void)
{
    uint8_t reg3[8] = {0}, reg4[48];
    memset(reg4, 0xaa, sizeof(reg4));
    cbs_read_register(3u, reg3, sizeof(reg3));
    cbs_read_register(4u, reg4, sizeof(reg4));
    CHECK(cbs_get32(reg3 + 4) == CBS_CHIP_ID);
#if CBS_CHIP_ID == 0x001F30E1u
    for (unsigned i = 0; i < 48u; ++i) CHECK(reg4[i] == 0u);
    CHECK(bb_sahara_images[0] == 21u);
#elif CBS_CHIP_ID == 0x001FE0E1u
    CHECK(reg4[0] == 0xd4u && reg4[47] == 0x87u);
    CHECK(bb_sahara_images[0] == 0x26u);
#endif
    if (!failures) printf("PASS Sahara ChipId (0x%08x) & PK-Hash\n", (unsigned)CBS_CHIP_ID);
}

#ifdef __cplusplus
#include "../commcenter/coachz_bb_channels.h"
#include "../commcenter/XiguaBasebandControlContext.h"
#include "../commcenter/MarbleReinsertPolicy.h"
#include <errno.h>
namespace cc_test {
static cbq_bridge bb_qmux;
static uint8_t bb_out[4096];
static uint32_t gNowMs = 10000u;
static volatile int32_t native_xigua_wds[32];
static volatile uint32_t native_xigua_refresh[16];
static XiguaBasebandControlContext bb_native_control = {1, 0, 1};
static constexpr unsigned CBP_MTU = 1500u;
static constexpr unsigned kWdsStopLeadMs = 10000u, kWdsSetupLeadMs = 80000u;
static uint32_t bb_now_ms() { return gNowMs; }
static uint64_t bb_now_ms64() { return gNowMs; }
struct PushedFrame { uint32_t channel, len; uint8_t data[256]; };
static PushedFrame gPushed[32];
static unsigned gPushedCount;
struct Tx { uint32_t local_port, node, port, len; uint8_t data[128]; uint32_t generation; };
static Tx bb_txq[32];
static uint32_t bb_tx_head, bb_tx_count;
static constexpr uint32_t kBbTxCap = 32;
struct OSData {
    uint32_t enabled = 1;
    unsigned getLength() { return sizeof enabled; }
    const void *getBytesNoCopy() { return &enabled; }
};
static OSData *bb_chosen(const char *, const char *) { static OSData opt; return &opt; }
#define OSSafeReleaseNULL(x) ((x) = nullptr)
static inline bool bb_cellular_has_time(uint32_t, unsigned) { return true; }
static inline bool marbleCanStart() { return true; }
static inline bool marbleDataLive(unsigned) { return true; }
static inline unsigned mdTarget(unsigned) { return 1u; }
static inline uint64_t mdCookie(unsigned) { return 0x100000101ull; }
static inline uint16_t mwdsFirstTxn() { return 0x7900u; }
static inline void marbleMonitor(QmWdsSession &, unsigned) {}
static inline bool marbleMonitorReply(QmWdsSession &, const uint8_t *, unsigned) { return false; }
static uint64_t mwdsCookie;

static void bb_push(uint32_t channel, const uint8_t *data, uint32_t len)
{
    if (gPushedCount < 32u) {
        auto &f = gPushed[gPushedCount++];
        f.channel = channel;
        f.len = len <= sizeof(f.data) ? len : (uint32_t)sizeof(f.data);
        if (f.len) memcpy(f.data, data, f.len);
    }
}

static bool bb_queue_tx(uint32_t local_port, uint32_t node, uint32_t port, const uint8_t *data, uint32_t len)
{
    if (bb_tx_count >= kBbTxCap || !data || len > sizeof(bb_txq[0].data)) return false;
    const uint32_t slot = local_port - CBQ_PORT_BASE;
    if (slot >= CBQ_MAX_CLIENTS || !bb_qmux.client[slot].used) return false;
    auto &e = bb_txq[(bb_tx_head + bb_tx_count++) % kBbTxCap];
    e.local_port = local_port;
    e.node = node;
    e.port = port;
    e.len = len;
    e.generation = bb_qmux.generation[slot];
    memcpy(e.data, data, len);
    return true;
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../commcenter/MarbleEmbedded.inc"
#include "../commcenter/CommCenterAttachProfile.inc"
#include "../commcenter/CommCenterUimRecovery.inc"
#pragma GCC diagnostic pop
#undef OSSafeReleaseNULL
namespace { [[maybe_unused]] void bb_embedded_withdraw_ifnet() {} }
static void run()
{
    cbq_init(&bb_qmux);
    native_xigua_wds[0] = 1;
    bb_embedded.epoch = 1;
    bb_embedded.admitted = true;
    cbq_server_new(&bb_qmux, CBD_SVC_WDS, 1u, 0u, 44u);
    /* Verify NIST FIPS 180-4 SHA-256 vectors */
    {
        uint8_t d[32];
        const uint8_t exp_empty[32] = {
            0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
            0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55
        };
        bb_carrier_sha256(reinterpret_cast<const uint8_t *>(""), 0u, d);
        CHECK(memcmp(d, exp_empty, 32u) == 0);

        const uint8_t exp_abc[32] = {
            0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
            0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad
        };
        bb_carrier_sha256(reinterpret_cast<const uint8_t *>("abc"), 3u, d);
        CHECK(memcmp(d, exp_abc, 32u) == 0);

        const char *vec2 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
        const uint8_t exp_vec2[32] = {
            0xcf,0x5b,0x16,0xa7,0x78,0xaf,0x83,0x80,0x03,0x6c,0xe5,0x9e,0x7b,0x04,0x92,0x37,
            0x0b,0x24,0x9b,0x11,0xe8,0xf0,0x7a,0x51,0xaf,0xac,0x45,0x03,0x7a,0xfe,0xe9,0xd1
        };
        bb_carrier_sha256(reinterpret_cast<const uint8_t *>(vec2), 112u, d);
        CHECK(memcmp(d, exp_vec2, 32u) == 0);
    }

    /* Check bb_embedded_host_allowed(): 0x00c8 MUST be allowed; Start(0x20)/Stop(0x21) stay blocked */
    uint8_t attach_req[15] = {
        CBQ_QMI_REQUEST, 0x01, 0x00, 0xc8, 0x00, 8, 0,
        0x10, 5, 0, 'c', 'm', 'n', 'e', 't'
    };
    uint8_t start_req[7] = { CBQ_QMI_REQUEST, 0x02, 0x00, 0x20, 0x00, 0, 0 };
    uint8_t stop_req[7]  = { CBQ_QMI_REQUEST, 0x03, 0x00, 0x21, 0x00, 0, 0 };
    CHECK(bb_embedded_host_allowed(CBD_SVC_WDS, attach_req, sizeof(attach_req)) == true);
    CHECK(bb_embedded_host_allowed(CBD_SVC_WDS, start_req, sizeof(start_req)) == false);
    CHECK(bb_embedded_host_allowed(CBD_SVC_WDS, stop_req, sizeof(stop_req)) == false);

    /* Allocate host WDS client */
    const int wds_slot = cbq_client_alloc(&bb_qmux, 0u, CBD_SVC_WDS);
    CHECK(wds_slot >= 0);
    const uint32_t wds_local = CBQ_PORT_BASE + unsigned(wds_slot);
    const cbq_result r_wds_req = {
        CBQ_TO_MODEM, sizeof(attach_req), 0u, 44u, wds_local, 0u, CBD_SVC_WDS, bb_qmux.client[wds_slot].cid
    };

    /* First 0x00c8 must forward to MPSS (not answered from cache) and hold bearer start while pending */
    CHECK(!bb_attach_answer(r_wds_req, attach_req));
    bb_attach_record_request(r_wds_req, attach_req);
    CHECK(!bb_attach_before_bearer(gNowMs));

    /* If MPSS returns QMI ERROR (0x5e), MUST NOT cache reply */
    uint8_t attach_err_rsp[14] = {
        CBQ_QMI_RESPONSE, 0x01, 0x00, 0xc8, 0x00, 7, 0,
        0x02, 4, 0, 1, 0, 0x5e, 0
    };
    const cbq_result r_wds_rsp = {
        CBQ_TO_HOST, sizeof(attach_err_rsp), 0u, 0u, wds_local, 0u, CBD_SVC_WDS, bb_qmux.client[wds_slot].cid
    };
    bb_attach_observe(r_wds_rsp, 44u, attach_err_rsp, sizeof(attach_err_rsp));
    CHECK(bb_attach_reply_bytes == 0u);

    /* Second 0x00c8 forwarded to MPSS, MPSS returns QMI SUCCESS -> cached, bb_attach_before_bearer == true */
    attach_req[1] = 0x02u;
    CHECK(!bb_attach_answer(r_wds_req, attach_req));
    bb_attach_record_request(r_wds_req, attach_req);
    CHECK(!bb_attach_before_bearer(gNowMs));
    uint8_t attach_ok_rsp[14] = {
        CBQ_QMI_RESPONSE, 0x02, 0x00, 0xc8, 0x00, 7, 0,
        0x02, 4, 0, 0, 0, 0, 0
    };
    bb_attach_observe(r_wds_rsp, 44u, attach_ok_rsp, sizeof(attach_ok_rsp));
    CHECK(bb_attach_reply_bytes == sizeof(attach_ok_rsp));
    CHECK(bb_attach_before_bearer(gNowMs));

    /* Simulate virtual Apple reset while physical embedded bearer stays active */
    bb_embedded.session.epoch = 1ull;
    bb_embedded.admitted = true;
    bb_embedded.closed = false;
    gPushedCount = 0u;
    attach_req[1] = 0x21u; attach_req[2] = 0x43u; /* txn = 0x4321 */
    CHECK(bb_attach_answer(r_wds_req, attach_req));
    CHECK(gPushedCount == 1u && gPushed[0].channel == CBH_QMUX1);
    CHECK(gPushed[0].len == CBQ_HDR + sizeof(attach_ok_rsp));
    CHECK(gPushed[0].data[CBQ_HDR] == CBQ_QMI_RESPONSE);
    CHECK(cbd_rd16(gPushed[0].data + CBQ_HDR + 1u) == 0x4321u);
    CHECK(cbd_rd16(gPushed[0].data + CBQ_HDR + 3u) == kWdsSetAttachProfile);
    CHECK(cbd_error(gPushed[0].data + CBQ_HDR, sizeof(attach_ok_rsp)) == 0u);

    /* Different TLV payload MUST NOT hit cache; recording it clears previous proof until MPSS confirms */
    uint8_t attach_req2[15] = {
        CBQ_QMI_REQUEST, 0x22, 0x43, 0xc8, 0x00, 8, 0,
        0x10, 5, 0, 'c', 'm', 'w', 'a', 'p'
    };
    CHECK(!bb_attach_answer(r_wds_req, attach_req2));
    bb_attach_record_request(r_wds_req, attach_req2);
    CHECK(bb_attach_reply_bytes == 0u);

    /* Overlapping concurrent 0x00c8 request marks both overlapped -> MUST NOT cache even on success */
    uint8_t attach_req3[15];
    memcpy(attach_req3, attach_req2, sizeof(attach_req3));
    attach_req3[1] = 0x23u;
    bb_attach_record_request(r_wds_req, attach_req3);
    attach_ok_rsp[1] = 0x22u; attach_ok_rsp[2] = 0x43u;
    bb_attach_observe(r_wds_rsp, 44u, attach_ok_rsp, sizeof(attach_ok_rsp));
    attach_ok_rsp[1] = 0x23u; attach_ok_rsp[2] = 0x43u;
    bb_attach_observe(r_wds_rsp, 44u, attach_ok_rsp, sizeof(attach_ok_rsp));
    CHECK(bb_attach_reply_bytes == 0u);

    /* Confirm clean write, then verify DEL_SERVER invalidates cached reply */
    attach_req2[1] = 0x24u; attach_req2[2] = 0x43u;
    bb_attach_record_request(r_wds_req, attach_req2);
    attach_ok_rsp[1] = 0x24u; attach_ok_rsp[2] = 0x43u;
    bb_attach_observe(r_wds_rsp, 44u, attach_ok_rsp, sizeof(attach_ok_rsp));
    CHECK(bb_attach_reply_bytes == sizeof(attach_ok_rsp));

    bb_embedded.epoch = 2;
    CHECK(!bb_attach_before_bearer(gNowMs));
    CHECK(!bb_attach_answer(r_wds_req, attach_req2));
    native_xigua_refresh[5] = 1;
    CHECK(bb_attach_before_bearer(gNowMs));
    bb_attach_record_request(r_wds_req, attach_req2);
    CHECK(!bb_attach_before_bearer(gNowMs));
    ++bb_qmux.generation[wds_slot];
    bb_attach_observe(r_wds_rsp, 44, attach_ok_rsp, sizeof attach_ok_rsp);
    CHECK(!bb_attach_reply_bytes && bb_attach_before_bearer(gNowMs));
    native_xigua_refresh[5] = 0;
    CHECK(bb_attach_before_bearer(gNowMs + kCarrierStartupGraceMs));
    bb_attach_peer_removed(0u, 44u);
    CHECK(bb_attach_reply_bytes == 0u);
    CHECK(!bb_attach_answer(r_wds_req, attach_req2));

    const uint8_t aid[] = { 0xa0, 0, 0, 0, 0x87, 0x10, 0x03 };
    /* 4. CommCenterUimRecovery: bb_uim_decode_dual, bb_uim_extract_card_states, bb_uim_recovery_encode */
    {
        /* Dual-slot extended TLV (gw count=2, c1x count=2, slots=2):
         * Slot 0: present, gw0=0xffff, 2 apps (ISIM app0 + USIM app1 DETECTED)
         * Slot 1: present, gw1=0x0100, 1 app (USIM app0 READY) */
        uint8_t ext[128] = {};
        unsigned at = 0u;
        ext[at++] = 2u; ext[at++] = 0xffu; ext[at++] = 0xffu; ext[at++] = 0x00u; ext[at++] = 0x01u;
        ext[at++] = 2u; ext[at++] = 0xffu; ext[at++] = 0xffu; ext[at++] = 0xffu; ext[at++] = 0xffu;
        ext[at++] = 2u; /* 2 slots */
        /* Slot 0 */
        ext[at++] = 1u; ext[at++] = 0u; ext[at++] = 3u; ext[at++] = 10u; ext[at++] = 0u; ext[at++] = 2u;
        /* app0: USIM(2), DETECTED(1), aid0 (wrong aid) */
        const uint8_t aid_a[7] = { 0xa0, 0, 0, 0, 0x87, 0x10, 0x01 };
        const uint8_t aid_b[7] = { 0xa0, 0, 0, 0, 0x87, 0x10, 0x02 };
        ext[at++] = 2u; ext[at++] = 1u; at += 4u;
        ext[at++] = 7u; memcpy(ext + at, aid_a, 7u); at += 7u; at += 7u;
        /* app1: USIM(2), DETECTED(1), aid_b (expected aid!) */
        ext[at++] = 2u; ext[at++] = 1u; at += 4u;
        ext[at++] = 7u; memcpy(ext + at, aid_b, 7u); at += 7u; at += 7u;
        /* Slot 1 */
        ext[at++] = 1u; ext[at++] = 0u; ext[at++] = 3u; ext[at++] = 10u; ext[at++] = 0u; ext[at++] = 1u;
        ext[at++] = 2u; ext[at++] = 7u; at += 4u;
        ext[at++] = 7u; memcpy(ext + at, aid, 7u); at += 7u; at += 7u;

        uint8_t exp_aid[2][32] = {};
        uint8_t exp_len[2] = { 7u, 0u };
        memcpy(exp_aid[0], aid_b, 7u);
        UsimSlotBinding parsed[2];
        CHECK(bb_uim_decode_dual(ext, at, parsed, exp_aid, exp_len) == true);
        CHECK(parsed[0].present && !parsed[0].ready && parsed[0].unbound);
        CHECK(parsed[0].aid_bytes == 7u && memcmp(parsed[0].aid, aid_b, 7u) == 0);
        CHECK(parsed[1].present && parsed[1].ready && !parsed[1].unbound);
        CHECK(parsed[1].aid_bytes == 7u && memcmp(parsed[1].aid, aid, 7u) == 0);
        CHECK(bb_uim_decode_dual(ext, at - 1u, parsed) == false);

        /* Wrap in 0x32 indication TLV 0x12 and verify bb_uim_extract_card_states */
        uint8_t ind[160] = {};
        ind[0] = 4u; ind[1] = 1u; ind[2] = 0u; ind[3] = 0x32u; ind[4] = 0u;
        uint32_t iw = 7u + cbd_tlv(ind + 7u, sizeof(ind) - 7u, 0x12u, ext, at);
        cbd_wr16(ind + 5u, iw - 7u);
        uint8_t states[2] = {};
        unsigned scount = 0u;
        CHECK(bb_uim_extract_card_states(ind, iw, states, &scount) == true);
        CHECK(scount == 2u && states[0] == 1u && states[1] == 1u);

        /* bb_uim_recovery_encode matches 0x0038 with txn 0x8f00 / 0x8f01 */
        UimSlotRecovery st = {};
        memcpy(st.aid, aid_b, 7u);
        st.aid_bytes = 7u;
        uint8_t rec_req[MR_REQ_MAX_LEN];
        CHECK(bb_uim_recovery_encode(0u, st, rec_req) == 24u);
        CHECK(rec_req[1] == 0x00u && rec_req[2] == 0x8fu && rec_req[3] == 0x38u && rec_req[10] == 0u && rec_req[15] == 1u);
        CHECK(bb_uim_recovery_encode(1u, st, rec_req) == 24u);
        CHECK(rec_req[1] == 0x01u && rec_req[2] == 0x8fu && rec_req[3] == 0x38u && rec_req[10] == 2u && rec_req[15] == 2u);
    }

    cbq_server_new(&bb_qmux, CBE_SVC_UIM, 1, 0, 45);
    cbq_result wire = {CBQ_TO_MODEM,7,0,45,CBQ_PORT_BASE,0,CBE_SVC_UIM,1};
    uint8_t card[] = {4,1,0,0x32,0,35,0,0x12,32,0, 1,0,0,0,1, 1,0,3,10,0,1,
                      2,7,0,0,0,0,7,0xa0,0,0,0,0x87,0x10,3,0,3,0,0,0,0,0};
    uint8_t req[] = {0,2,0,0x6e,0,0,0};
    uint8_t rsp[] = {2,2,0,0x6e,0,7,0,2,4,0,0,0,0,0};
    bb_uim_recovery_card(card,sizeof card);
    bb_uim_recovery_request(wire,req);
    card[11] = card[12] = 0xff; card[22] = 1;
    bb_uim_recovery_card(card,sizeof card);
    bb_uim_recovery_observe(wire,0,44,rsp,sizeof rsp);
    gNowMs += kUimRecoverySettleMs;
    bb_uim_recovery_poll(); CHECK(!bb_tx_count);
    bb_uim_recovery_observe(wire,0,45,rsp,sizeof rsp);
    bb_uim_recovery_poll(); CHECK(bb_tx_count == 1 && bb_txq[0].data[3] == 0x38);
    wire.local_port = bb_txq[0].local_port;
    rsp[1] = 0; rsp[2] = 0x8f; rsp[3] = 0x38;
    CHECK(bb_uim_recovery_reply(wire,0,45,rsp,sizeof rsp));
    bb_uim_recovery_poll(); CHECK(bb_tx_count == 1 && bb_uim_recovery.client_slot == -1);
    bb_uim_recovery_reset(); CHECK(!bb_uim_recovery.sim[0].aid_bytes);
    if (!failures) puts("PASS WDS attach profile, client lifetime & UIM recovery");
}
} // namespace cc_test

/* Minimal isolated harness exercising the real ipa/QcomIpaWan.inc (mwOpen, mwProgram,
 * mwControl, mwPoll) with SM8550 IPA v5.5 HWIO readback masks and repeated 0x23 updates. */
namespace wan_test_harness {
#include "../commcenter/XiguaBasebandTx.h"
static constexpr uint32_t kFatal = 1u << 31;
static constexpr uint32_t kEvSend = 1u, kEvRx = 2u;
static volatile uint32_t native_xigua_wan_irq[4];
static bool sdx70BoolFlag(const char *, bool selected) { return selected; }
static auto armcpu_spi_attach = +[](unsigned id, bool, void (*)(void *), void *, void *, void *) {
    return id == 464u ? 0 : -EINVAL;
};
static auto armcpu_spi_mask = +[](unsigned, bool) { return 0; };
static void IOLog(const char *, ...) {}

struct FakeMmio {
    uint32_t words[0x26000 / 4u];
    bool is_gsi;
};
struct FakeDmaOwner {
    uint8_t *buf;
    void *getBytesNoCopy() const { return buf; }
};
struct { FakeDmaOwner *owner; } ipaDma = {};

static FakeMmio ipaConfig = {}, ipaGsi = {};
static uint32_t gNowMs = 1000u;
static bool xiguaAdmitted = true, xiguaOwner = true, gBasebandConfigured = true;
static uint64_t xiguaEpoch = 1ull;
static uint32_t gSlave = 0u, gTxCount = 0u;
static volatile uint32_t native_xigua_wan[32] = {};
static volatile uint32_t native_xigua_timers[16] = {};
static volatile uint32_t native_xigua_data[24] = {};
static volatile int32_t native_xigua_uim[12] = {};
static volatile int32_t native_xigua_nas2[4] = {};
static volatile int32_t native_xigua_ingress[12] = {};
static volatile int32_t native_xigua_ims_excluded = 0;
static volatile int32_t native_ipa_dma[12] = {};
static volatile int32_t native_ipa_gsi[16] = {};
static volatile int32_t native_ipa_ap[16] = {};
static volatile int32_t native_ipa_publish[12] = {};
static volatile int32_t native_ipa_notify[12] = {};
static struct MarbleFilterCache ipaFilters = {};
static struct QcomGsiRing ipaRings[4] = {};
static struct { uint32_t node, port; } radioPeers[4] = {};
static struct { int sockets, cards; } ms = {};
static void (*gDataReceiver)(uint32_t, const uint8_t *, uint32_t, uint32_t) = nullptr;

namespace qcomIms {
struct Dispatch { explicit Dispatch(unsigned) {} };
struct FakeClient { unsigned current; };
struct FakePdp {
    unsigned slot_index, ip_family;
    bool accepted, indicated, failure, closing, completed;
    uint32_t requester_node;
    QmWdsSession wds;
};
static FakePdp imsdcm_pdp[2] = {};
static FakeClient client(unsigned) { return { 0u }; }
static uint64_t imsdcm_packet_epoch() { return 0ull; }
}

static inline bool msSecondaryOnly(int, int, const volatile int32_t *, int32_t) { return false; }
static inline uint32_t mft_ms() { return gNowMs; }
static inline void IOSleep(unsigned) {}
static inline void wake(uint32_t) {}
static inline void cleanToPoc(const void *, size_t) {}
static inline int observeIpaAp() { return native_ipa_ap[11] ? -EIO : 0; }

static inline uint32_t rd(const FakeMmio &m, uint32_t off)
{
    return (off < sizeof(m.words)) ? m.words[off / 4u] : 0u;
}
static inline void wr(FakeMmio &m, uint32_t off, uint32_t val)
{
    if (off >= sizeof(m.words)) return;
    if (!m.is_gsi && off >= QCOM_IPA_REG_ENDP_BASE) {
        const uint32_t sub = (off - QCOM_IPA_REG_ENDP_BASE) % QCOM_IPA_REG_ENDP_STRIDE;
        /* Emulate exact SM8550 IPA v5.5 HWIO writable masks (dump/ipa5.5/ipa_hwio.h):
         *   IPA_ENDP_STATUS_n (+0x40):        RMSK = 0x3ff
         *   IPA_ENDP_INIT_PROD_CFG_n (+0x6c): RMSK = 0xfffffff7 */
        if (sub == 0x40u) val &= 0x3ffu;
        else if (sub == QCOM_IPA_ENDP_INIT_PROD_CFG) val &= 0xfffffff7u;
    }
    m.words[off / 4u] = val;
    if (m.is_gsi) {
        if (off == QcomGsiChClear) {
            m.words[QcomGsiChIrq / 4u] &= ~val;
        } else if (off == QcomGsiChCmd && (val >> 24) == 1u) {
            const uint32_t ch = val & 0xffu;
            const uint32_t ctx = 0x14000u + ch * 128u;
            m.words[ctx / 4u] = (m.words[ctx / 4u] & ~(0xfu << 20)) | (2u << 20); /* STARTED */
            m.words[QcomGsiChIrq / 4u] |= (1u << ch);
        }
    }
}

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../ipa/QcomIpaWan.inc"
#pragma GCC diagnostic pop

static void init_env(uint8_t *arena_buf, FakeDmaOwner &dma_owner, bool timers_enabled)
{
    memset(&ipaConfig, 0, sizeof(ipaConfig));
    memset(&ipaGsi, 0, sizeof(ipaGsi));
    ipaGsi.is_gsi = true;
    memset(arena_buf, 0, MwArena);
    dma_owner.buf = arena_buf;
    ipaDma.owner = &dma_owner;
    baseband = {};
    mwIrqArmed = 0; mwIrqOn = 0; mwIrqEmpty = 0;
    xiguaAdmitted = true; xiguaOwner = true; gBasebandConfigured = true;
    xiguaEpoch = 1ull; gSlave = 0u; gTxCount = 0u; gNowMs = 1000u;
    memset((void *)native_xigua_wan, 0, sizeof(native_xigua_wan));
    memset((void *)native_xigua_timers, 0, sizeof(native_xigua_timers));
    memset((void *)native_xigua_data, 0, sizeof(native_xigua_data));
    memset((void *)native_xigua_uim, 0, sizeof(native_xigua_uim));
    memset((void *)native_ipa_dma, 0, sizeof(native_ipa_dma));
    memset((void *)native_ipa_gsi, 0, sizeof(native_ipa_gsi));
    memset((void *)native_ipa_ap, 0, sizeof(native_ipa_ap));
    memset((void *)native_ipa_publish, 0, sizeof(native_ipa_publish));
    memset((void *)native_ipa_notify, 0, sizeof(native_ipa_notify));
    memset(&ipaFilters, 0, sizeof(ipaFilters));

    native_xigua_wan[0] = 1u;
    native_xigua_timers[0] = timers_enabled ? 1u : 0u;
    native_xigua_timers[7] = timers_enabled ? 1u : 0u;
    native_xigua_uim[3] = 1;
    native_ipa_dma[6] = MwArena;
    native_ipa_gsi[0] = 3;
    native_ipa_ap[0] = 6;

    /* Valid WDA data format matching mwReady() */
    native_xigua_data[10] = 1u;
    native_xigua_data[12] = 0x1efu;
    native_xigua_data[4] = 2u; native_xigua_data[5] = 5u; native_xigua_data[6] = 5u;
    native_xigua_data[7] = 1u; native_xigua_data[8] = 2048u;
    native_xigua_data[13] = 2u; native_xigua_data[14] = 5u; native_xigua_data[15] = 5u;
    native_xigua_data[16] = 1u; native_xigua_data[17] = 2048u;
    native_xigua_data[18] = 1u; native_xigua_data[19] = 2048u;

    /* Gen 1 rules published and 0x24 acknowledged */
    ipaFilters.count = 1u;
    ipaFilters.generation = 1u;
    native_ipa_publish[0] = 1; native_ipa_publish[1] = 1; native_ipa_publish[2] = 0;
    native_ipa_publish[8] = 5; native_ipa_publish[9] = 4; native_ipa_publish[10] = 1;
    native_ipa_publish[11] = 0;
    native_ipa_notify[0] = 1; native_ipa_notify[1] = 1; native_ipa_notify[4] = 1;
    native_ipa_notify[6] = 0; native_ipa_notify[7] = 1;

    for (unsigned i = 0; i < 4u; ++i) {
        qcom_gsi_ring(&ipaRings[i], i, 32u, 32u, MwArena);
        const auto &r = ipaRings[i];
        ipaGsi.words[r.ch_context / 4u] = (1u << 20); /* ALLOCATED */
        ipaGsi.words[r.ev_context / 4u] = (1u << 20);
        ipaGsi.words[(r.ch_context + 8u) / 4u] = r.transfer[2];
        ipaGsi.words[(r.ev_context + 8u) / 4u] = r.completion[2];
        ipaGsi.words[(r.ev_context + 0x10u) / 4u] = r.completion[2];
        ipaGsi.words[(r.ch_context + 0x48u) / 4u] = qcom_gsi_qos(&r);
    }
    gDataReceiver = [](uint32_t, const uint8_t *, uint32_t, uint32_t) {};
}
} /* namespace wan_test_harness */

static void test_wan_open_and_second_filter_rule(void)
{
    uint8_t *arena_buf = (uint8_t *)calloc(1u, MwArena);
    CHECK(arena_buf != NULL);
    if (!arena_buf) return;
    wan_test_harness::FakeDmaOwner dma_owner = { arena_buf };

    /* 1. mwOpen() with sdx70-timers=1 writes 23 registers and satisfies marbleTransport() */
    {
        using namespace wan_test_harness;
        init_env(arena_buf, dma_owner, true);
        CHECK(mwControl() == true);
        mwPoll();
        CHECK(baseband.error == 0 && native_xigua_wan[1] == 5u && native_xigua_wan[2] == 0u);
        CHECK(native_xigua_wan[3] == 23u && native_xigua_wan[3] == mwExpectedRegCount(1));
        CHECK(native_xigua_timers[11] == 1u && native_xigua_wan[7] == 2u && native_xigua_wan[8] == 2u);
        CHECK(mwTransportReady(native_xigua_wan, native_xigua_timers) == 1);
        CHECK(mwInterrupts());
        mwIrqArm();
        CHECK(rd(ipaGsi, QcomGsiIeobIrqMsk) == kMwRings);
        CHECK(rd(ipaGsi, QcomGsiTypeIrqMsk) == QcomGsiTypeIeob);
        wr(ipaGsi, QcomGsiIeobIrq, kMwRings);
        mwIsr(nullptr);
        CHECK(native_xigua_wan_irq[0] == 1 && !mwIrqArmed);
        CHECK(!rd(ipaGsi, QcomGsiIeobIrqMsk) && rd(ipaGsi, QcomGsiIeobClear) == kMwRings);
        wr(ipaGsi, QcomGsiIeobIrq, 0);
        /* Verify SM8550 IPA v5.5 ep 2 ENDP_STATUS (+0x40) = 0x22d and ep 24 PROD_CFG (+0x6c) = 1 */
        const unsigned ep2 = QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * QCOM_IPA_V55_EP_WAN_TX;
        const unsigned ep24 = QCOM_IPA_REG_ENDP_BASE + QCOM_IPA_REG_ENDP_STRIDE * QCOM_IPA_V55_EP_WAN_RX;
        CHECK(rd(ipaConfig, ep2 + 0x40u) == 0x22du);
        CHECK(rd(ipaConfig, ep24 + QCOM_IPA_ENDP_INIT_PROD_CFG) == QCOM_IPA_V55_TX_INSTANCE_DL);
        qcom_sdx70_wan_publication(1u);
        CHECK(baseband.published == true);

        /* 2. Simulate 2nd INSTALL_FILTER_RULE_REQ (0x23) from MPSS while WAN is active:
         *    (a) staged (gen=2, pub still gen=1, notify still gen=1)
         *    (b) published to Bank 1 (gen=2, pub=2, pub[8]=6, 0x24 txn=3 in flight)
         *    (c) 0x24 txn=3 acknowledged (notify[4]=2, notify[6]=0, notify[7]=1)
         *    mwControl() and mwPoll() MUST stay healthy across ALL three phases! */
        uint8_t req23[256];
        memset(req23, 0, sizeof(req23));
        struct ci_buf b = { req23, sizeof(req23), 0, 0 };
        ci_header(&b, CI_QMI_REQUEST, 12u, 0x23u);
        uint8_t rule_tlv[1 + MarbleRuleSize];
        memset(rule_tlv, 0, sizeof(rule_tlv));
        rule_tlv[0] = 1u;
        rule_tlv[1 + 0] = 1u; /* IPv6 */
        rule_tlv[1 + 4] = 0x02u;
        rule_tlv[1 + 8] = 1u;
        rule_tlv[1 + 9] = 17u; /* UDP */
        rule_tlv[1 + 158] = 1u;
        rule_tlv[1 + 159] = 4u;
        rule_tlv[1 + 168] = 0x77u;
        ci_u8(&b, 0x15u); ci_u16(&b, (uint16_t)sizeof(rule_tlv)); ci_put(&b, rule_tlv, sizeof(rule_tlv));
        const size_t req_len = ci_finish(&b);
        struct ci_msg m23;
        CHECK(ci_parse(req23, req_len, &m23) && marble_stage_filters(&ipaFilters, &m23) == 0);
        CHECK(ipaFilters.generation == 2u && native_ipa_publish[11] == 0);

        uint8_t rsp23[64];
        struct ci_msg mr;
        uint16_t qerr = 0xffffu;
        const size_t rsp_len = marble_filter_reply(&ipaFilters, m23.txn, rsp23, sizeof(rsp23));
        CHECK(rsp_len > 14u && ci_parse(rsp23, rsp_len, &mr) && ci_result(&mr, &qerr) == 0 && qerr == 0u);

        /* Phase (a): staged gen=2 before publish */
        gNowMs += 100u;
        CHECK(mwControl() == true);
        mwPoll();
        CHECK(baseband.error == 0 && native_xigua_wan[2] == 0u && baseband.published == true);

        /* Phase (b): published gen=2 (Bank 1, 6 cmds), 0x24 txn=3 sent and awaiting reply */
        native_ipa_publish[1] = 2; native_ipa_publish[8] = 6; native_ipa_publish[10] = 2;
        native_ipa_notify[1] = 2; native_ipa_notify[4] = 2; native_ipa_notify[6] = -3;
        gNowMs += 100u;
        CHECK(mwControl() == true);
        mwPoll();
        CHECK(baseband.error == 0 && native_xigua_wan[2] == 0u && baseband.published == true);

        /* Phase (c): 0x24 txn=3 acknowledged */
        uint8_t nrsp[32];
        const size_t nrsp_len = ci_success_rsp(nrsp, sizeof(nrsp), 3u, 0x24u);
        CHECK(marble_ipa_notify_reply_txn(nrsp, nrsp_len, 3u) == 0);
        native_ipa_notify[6] = 0; native_ipa_notify[7] = 1;
        gNowMs += 100u;
        CHECK(mwControl() == true);
        mwPoll();
        CHECK(baseband.error == 0 && native_xigua_wan[2] == 0u &&
              native_ipa_publish[11] == 0 && baseband.published == true);

        /* Negative check: real HW publish fault (native_ipa_publish[2] != 0) fails closed */
        native_ipa_publish[2] = -EIO;
        CHECK(mwControl() == false);
        mwPoll();
        CHECK(baseband.error == ENETDOWN && native_xigua_wan[2] == ENETDOWN && !baseband.published);
    }

    /* 3. mwOpen() with sdx70-timers=0 writes 19 registers and satisfies marbleTransport() */
    {
        using namespace wan_test_harness;
        init_env(arena_buf, dma_owner, false);
        CHECK(mwControl() == true);
        mwPoll();
        CHECK(baseband.error == 0 && native_xigua_wan[1] == 5u && native_xigua_wan[2] == 0u);
        CHECK(native_xigua_wan[3] == 19u && native_xigua_wan[3] == mwExpectedRegCount(0));
        CHECK(native_xigua_wan[7] == 2u && native_xigua_wan[8] == 2u);
        CHECK(mwTransportReady(native_xigua_wan, native_xigua_timers) == 1);
    }

    free(arena_buf);
    if (!failures) printf("PASS QcomIpaWan.inc mwOpen (timers=1->23, timers=0->19) & 2nd 0x23 Live Update\n");
}
#endif

int main(void)
{
    test_control_context_64bit();
    test_queue_and_dual_sim();
    test_ipa_v55();
    test_ipa_tables_wan_and_handshake();
    test_smem_497_mpss_alloc();
    test_bootstage_and_radio_peers();
    test_smmu_4k_sid_0x4a0();
    test_qmap_mux_split();
    test_sm8550_transport();
    test_nas_plmn_and_ims_pref();
    test_no_sim_absent_and_cellular_settings();
    test_sahara_chip_and_pk_hash();
#ifdef __cplusplus
    test_ims_verify_stop_and_dsds_and_voice();
    cc_test::run();
    test_wan_open_and_second_filter_rule();
#endif
    return failures ? 1 : 0;
}
