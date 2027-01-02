/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Qualcomm SM8550 (SDX70) IPA v5.5 + GSI 3.0 hardware layout, resource groups,
 * SRAM guard helpers, and AP EE0 ring definitions.
 */
#ifndef QCOM_IPA_V55_H
#define QCOM_IPA_V55_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* MMIO windows (SM8550) */
#define QCOM_IPA_V55_REG_BASE        0x03f40000ull
#define QCOM_IPA_V55_REG_SIZE        0x00010000ull
#define QCOM_IPA_V55_SHARED_BASE     0x03f50000ull
#define QCOM_IPA_V55_SHARED_SIZE     0x00005000ull
#define QCOM_IPA_V55_GSI_BASE        0x03e04000ull
#define QCOM_IPA_V55_GSI_SIZE        0x000fc000ull

/* IMEM & SMEM windows
 * Official SM8550 (kalama) kalama-ipa.dtsi / kalamap-qcs.dtsi / nuwa DTBO:
 *   qcom,additional-mapping = <0x146A8000 0x146A8000 0x2000>; (modem tables in IMEM,
 *   immediately below qcom,msm-imem@146aa000). Mainline ipa_data-v5.5.c / sm8550.dtsi
 *   list 0x14688000, which is off by 0x20000 and faults on real SM8550 silicon. */
#define QCOM_IPA_V55_IMEM_ADDR       0x146a8000u
#define QCOM_IPA_V55_IMEM_SIZE       0x00002000u
#define QCOM_IPA_V55_SMEM_BASE       0x81d00000u
#define QCOM_IPA_V55_SMEM_WINDOW     0x00200000u
#define QCOM_IPA_V55_SMEM_ITEM       497u
#define QCOM_IPA_V55_SMEM_SIZE       0x0000b000u

/* APPS SMMU SIDs (SM8550) */
#define QCOM_IPA_V55_SMMU_BASE       0x15000000ull
#define QCOM_IPA_V55_SMMU_SIZE       0x00100000ull
#define QCOM_IPA_V55_SID_AP          0x04a0u
#define QCOM_IPA_V55_SID_UC          0x04a2u /* Never map to AP context bank */

/* GIC SPIs (SM8550) */
#define QCOM_IPA_V55_SPI_IPA         654u
#define QCOM_IPA_V55_SPI_GSI         432u
#define QCOM_IPA_V55_GSI_INTID       (32u + QCOM_IPA_V55_SPI_GSI)

/* IPA v5.5 routing / endpoint parameters */
#define QCOM_IPA_V55_MODEM_ROUTE_COUNT  11u
#define QCOM_IPA_V55_EP_WAN_TX          2u
#define QCOM_IPA_V55_EP_MODEM_AP_TX     12u
#define QCOM_IPA_V55_EP_CMD_TX          14u
#define QCOM_IPA_V55_EP_MODEM_DL_NLO    15u
#define QCOM_IPA_V55_EP_LAN_RX          16u
/* Official SM8550 dataipa [IPA_5_5] consumer pipe mapping (sm8550 ipa_utils.c):
 *   ep 21 = Q6_UL_NLO_ACK_CONS (ch 6), ep 22 = Q6_WAN_CONS (ch 7),
 *   ep 23 = APPS_WAN_COAL_CONS (ch 4), ep 24 = APPS_WAN_CONS (ch 1). */
#define QCOM_IPA_V55_EP_MODEM_AP_RX     22u
#define QCOM_IPA_V55_EP_WAN_RX          24u

/* IPA register offsets relative to QCOM_IPA_V55_REG_BASE
 * Verified against torvalds/linux/drivers/net/ipa/reg/ipa_reg-v5.5.c and
 * SM8550 dataipa ipahal_reg.c (IPA_HW_v5_5). */
#define QCOM_IPA_REG_FLAVOR_0             0x0000u
#define QCOM_IPA_REG_COMP_CFG             0x0048u
#define QCOM_IPA_COMP_CFG_GSI_INORDER_DIS ((1u << 7) | (1u << 8))
#define QCOM_IPA_REG_CLKON_CFG            0x0050u
#define QCOM_IPA_REG_ROUTE                0x0054u
#define QCOM_IPA_V55_ROUTE_DEFAULT        ((QCOM_IPA_V55_EP_LAN_RX << 8) | QCOM_IPA_V55_EP_LAN_RX)
#define QCOM_IPA_REG_SHARED_MEM_SIZE      0x005cu
#define QCOM_IPA_REG_QSB_MAX_WRITES       0x0070u
#define QCOM_IPA_REG_QSB_MAX_READS        0x0074u
#define QCOM_IPA_REG_FILT_ROUT_CACHE_FLUSH 0x0404u
#define QCOM_IPA_CACHE_FLUSH_ROUTER       (1u << 0)
#define QCOM_IPA_CACHE_FLUSH_FILTER       (1u << 4)
#define QCOM_IPA_REG_PROC_CTX_BASE        0x0478u
#define QCOM_IPA_REG_IDLE_INDICATION_CFG  0x04a8u
#define QCOM_IPA_V55_IDLE_DEBOUNCE_THRESH 256u
#define QCOM_IPA_REG_QTIME_TIMESTAMP      0x04acu
#define QCOM_IPA_REG_QTIME_DIVIDER        0x04b0u
#define QCOM_IPA_REG_QTIME_GRANULARITY    0x04b4u
#define QCOM_IPA_REG_SRC_RSRC_BASE        0x0500u
#define QCOM_IPA_REG_DST_RSRC_BASE        0x0600u
#define QCOM_IPA_REG_ENDP_BASE            0x1000u
#define QCOM_IPA_REG_ENDP_STRIDE          0x0080u
/* IPA v5.5 per-endpoint sub-offsets shifted +4 B from v5.0 (SM8550 dataipa ipahal_reg.c:5161-5178):
 *   IPA_ENDP_INIT_CTRL_STATUS_n = 0x1068 (+0x68), IPA_ENDP_INIT_PROD_CFG_n = 0x106C (+0x6c). */
#define QCOM_IPA_ENDP_INIT_CTRL_STATUS    0x0068u
#define QCOM_IPA_ENDP_INIT_PROD_CFG       0x006cu
#define QCOM_IPA_V55_TX_INSTANCE_UL       0u
#define QCOM_IPA_V55_TX_INSTANCE_DL       1u
/* SM8550 dataipa ipa_dp.c:5717-5728 + ipahal_reg.c:680-697,5145-5147 + ipa_reg-v5.5.c:445-452:
 * APPS_WAN_PROD (ep 2) ENDP_STATUS_n (+0x40): STATUS_EN=1 | STATUS_ENDP=22 (Q6_WAN_CONS) | STATUS_PKT_SUPPRESS=1. */
#define QCOM_IPA_V55_WAN_TX_STATUS        (1u | (QCOM_IPA_V55_EP_MODEM_AP_RX << 1) | (1u << 9))
/* AP EE0 IPA_IRQ_STTS (0xc008 + 0x1000 * GSI_EE_AP, torvalds/linux ipa_reg-v5.5.c:483). */
#define QCOM_IPA_REG_IRQ_STTS             0x0000c008u

/* SM8550 apps_smmu (0x15000000) context bank fault GIC INTID (32 + SPI).
 * Verified against torvalds/linux/arch/arm64/boot/dts/qcom/sm8550.dtsi:
 *   banks  0..21 -> SPI  97 + bank
 *   banks 22..33 -> SPI 181 + (bank - 22)
 *   banks 34..64 -> SPI 315 + (bank - 34)
 *   banks 65..79 -> SPI 395 + (bank - 65) */
static inline uint32_t qcom_ipa_v55_smmu_cb_intid(unsigned bank)
{
    if (bank < 22u) return 32u + 97u + bank;
    if (bank < 34u) return 32u + 181u + (bank - 22u);
    if (bank < 65u) return 32u + 315u + (bank - 34u);
    if (bank < 80u) return 32u + 395u + (bank - 65u);
    return 0u;
}

/* Resource groups: 6 source groups (UL, DL, U2, U3, URLLC, U_RX_QC),
 * 7 destination groups (UL, DL, U2, U3, U4, UC, DRB_IP). */
#define QCOM_IPA_V55_SRC_RSRC_TYPES     5u
#define QCOM_IPA_V55_SRC_RSRC_WORDS     3u /* grp 01, 23, 45 */
#define QCOM_IPA_V55_SRC_GROUP_COUNT    6u
#define QCOM_IPA_V55_DST_RSRC_TYPES     3u
#define QCOM_IPA_V55_DST_RSRC_WORDS     4u /* grp 01, 23, 45, 67 */
#define QCOM_IPA_V55_DST_GROUP_COUNT    7u

#define QCOM_IPA_RSRC_PACK(xmin, xmax, ymin, ymax) \
    (((uint32_t)(xmin) & 0x3fu) | (((uint32_t)(xmax) & 0x3fu) << 8) | \
     (((uint32_t)(ymin) & 0x3fu) << 16) | (((uint32_t)(ymax) & 0x3fu) << 24))

/* Exact SM8550 IPA v5.5 source resource group limits */
static const uint32_t qcom_ipa_v55_rsrc_src[QCOM_IPA_V55_SRC_RSRC_TYPES][QCOM_IPA_V55_SRC_RSRC_WORDS] = {
    /* 0: PKT_CONTEXTS: UL(3,9) DL(4,10) U2(0,0) U3(0,0) URLLC(1,63) U_RX_QC(0,63) */
    { QCOM_IPA_RSRC_PACK(3, 9, 4, 10),   QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(1, 63, 0, 63) },
    /* 1: DESCRIPTOR_LISTS: UL(9,9) DL(12,12) U2(0,0) U3(0,0) URLLC(10,10) U_RX_QC(0,0) */
    { QCOM_IPA_RSRC_PACK(9, 9, 12, 12),  QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(10, 10, 0, 0) },
    /* 2: DESCRIPTOR_BUFF: UL(9,9) DL(24,24) U2(0,0) U3(0,0) URLLC(20,20) U_RX_QC(0,0) */
    { QCOM_IPA_RSRC_PACK(9, 9, 24, 24),  QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(20, 20, 0, 0) },
    /* 3: HPS_DMARS: UL(0,63) DL(0,63) U2(0,0) U3(0,0) URLLC(1,63) U_RX_QC(0,63) */
    { QCOM_IPA_RSRC_PACK(0, 63, 0, 63),  QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(1, 63, 0, 63) },
    /* 4: ACK_ENTRIES: UL(22,22) DL(16,16) U2(0,0) U3(0,0) URLLC(16,16) U_RX_QC(0,0) */
    { QCOM_IPA_RSRC_PACK(22, 22, 16, 16), QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(16, 16, 0, 0) },
};

/* Exact SM8550 IPA v5.5 destination resource group limits */
static const uint32_t qcom_ipa_v55_rsrc_dst[QCOM_IPA_V55_DST_RSRC_TYPES][QCOM_IPA_V55_DST_RSRC_WORDS] = {
    /* 0: DATA_SECTORS: UL(6,6) DL(5,5) U2..UC(0,0) DRB_IP(39,39) */
    { QCOM_IPA_RSRC_PACK(6, 6, 5, 5),   QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(39, 39, 0, 0) },
    /* 1: DPS_DMARS: UL(0,3) DL(0,3) */
    { QCOM_IPA_RSRC_PACK(0, 3, 0, 3),   QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(0, 0, 0, 0) },
    /* 2: ULSO_SEGMENTS: UL(0,63) DL(0,63) */
    { QCOM_IPA_RSRC_PACK(0, 63, 0, 63), QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(0, 0, 0, 0), QCOM_IPA_RSRC_PACK(0, 0, 0, 0) },
};

/* QSB master limits (SM8550 dataipa ipa_utils.c:1017-1021,1055-1056,7623-7633):
 *   [IPA_5_5][DDR]  = { ot_reads=16 (4-bit 0 = unlimited), ot_writes=12, ot_read_beats=0 }
 *   [IPA_5_5][PCIE] = { ot_reads=16 (4-bit 0 = unlimited), ot_writes=8,  ot_read_beats=0 }
 *   IPA_QSB_MAX_WRITES (0x70): GEN_QMB_0 (DDR)=12 in bits 3:0, GEN_QMB_1 (PCIe)=8 in bits 7:4.
 *   IPA_QSB_MAX_READS  (0x74): 0 (unlimited on both masters; 16 & 0xf == 0). */
#define QCOM_IPA_V55_QSB_MAX_WRITES     ((12u) | (8u << 4))
#define QCOM_IPA_V55_QSB_MAX_READS      0x00000000u

/* IPA v5.5 SRAM local memory region offsets (relative to QCOM_IPA_V55_SHARED_BASE) */
#define QCOM_IPA_SRAM_UC_EVENT_RING     0x0000u
#define QCOM_IPA_SRAM_UC_SHARED         0x1000u
#define QCOM_IPA_SRAM_UC_INFO           0x1080u
#define QCOM_IPA_SRAM_V4_FILTER_HASHED  0x1288u
#define QCOM_IPA_SRAM_V4_FILTER         0x1308u
#define QCOM_IPA_SRAM_V6_FILTER_HASHED  0x1388u
#define QCOM_IPA_SRAM_V6_FILTER         0x1408u
#define QCOM_IPA_SRAM_V4_ROUTE_HASHED   0x1488u
#define QCOM_IPA_SRAM_V4_ROUTE          0x1528u
#define QCOM_IPA_SRAM_V6_ROUTE_HASHED   0x15c8u
#define QCOM_IPA_SRAM_V6_ROUTE          0x1668u
#define QCOM_IPA_SRAM_MODEM_HEADER      0x1708u
#define QCOM_IPA_SRAM_MODEM_HEADER_SZ   0x0240u
#define QCOM_IPA_SRAM_MODEM_PROC_CTX    0x1b40u
#define QCOM_IPA_SRAM_MODEM_PROC_CTX_SZ 0x0b20u
#define QCOM_IPA_SRAM_STATS_QUOTA_MODEM 0x2868u
#define QCOM_IPA_SRAM_STATS_QUOTA_SZ    0x0060u
#define QCOM_IPA_SRAM_AP_V4_FILTER      0x29b8u
#define QCOM_IPA_SRAM_STATS_FR          0x2cd0u
#define QCOM_IPA_SRAM_STATS_FR_SZ       0x0ba0u
#define QCOM_IPA_SRAM_STATS_DROP        0x3870u
#define QCOM_IPA_SRAM_STATS_DROP_SZ     0x0020u
#define QCOM_IPA_SRAM_MODEM             0x3898u
#define QCOM_IPA_SRAM_MODEM_SZ          0x0d48u
#define QCOM_IPA_SRAM_PDN_CONFIG        0x4ee8u
#define QCOM_IPA_SRAM_PDN_CONFIG_SZ     0x0100u

/* SM8550 IPA v5.5 Q6 FnR stats slice inside IPA_MEM_STATS_FILTER_ROUTE (0x2cd0, 0x0ba0 = 186 * 16 B):
 * AP owns indices 0..127 (0x800 B); modem Q6 owns indices 128..179 (52 * 16 B = 0x340 B; 180 * 16 = 0xb40 <= 0xba0).
 * Verified against Linux ipa_data-v5.5.c and SM8550 dataipa ipa_i.h / ipa_qmi_service.c. */
#define QCOM_IPA_V55_Q6_FNR_START_IDX   128u
#define QCOM_IPA_V55_Q6_FNR_COUNT       52u
#define QCOM_IPA_V55_Q6_FNR_END_IDX     (QCOM_IPA_V55_Q6_FNR_START_IDX + QCOM_IPA_V55_Q6_FNR_COUNT - 1u)
#define QCOM_IPA_V55_Q6_FNR_STATS_SIZE  (QCOM_IPA_V55_Q6_FNR_COUNT * 16u)

/* Validate dynamic IPA_FLAVOR_0 and IPA_SHARED_MEM_SIZE hardware words.
 * SM8550 IPA v5.5 has >= 24 endpoints, >= 6 src / 7 dst groups, and >= 0x5000 SRAM
 * (SHARED_MEM_SIZE holds SRAM size in 8-byte words in bits 15:0, offset in bits 31:16). */
static inline int qcom_ipa_v55_flavor_valid(uint32_t flavor, uint32_t shared)
{
    const uint32_t pipes = flavor & 0xffu;
    const uint32_t shared_bytes = (shared & 0xffffu) * 8u;
    return flavor != 0u && flavor != 0xffffffffu && pipes >= 24u &&
           shared != 0u && shared != 0xffffffffu && shared_bytes >= QCOM_IPA_V55_SHARED_SIZE;
}

/* Install or verify 2-word (0xdeadbeef) SRAM canaries before every guarded IPA v5.5 region. */
static inline int qcom_ipa_v55_sram_guards(volatile uint32_t *ram, size_t bytes,
                                           uint32_t flavor, uint32_t shared, int install)
{
    static const uint16_t starts[] = {
        QCOM_IPA_SRAM_V4_FILTER_HASHED, QCOM_IPA_SRAM_V4_FILTER,
        QCOM_IPA_SRAM_V6_FILTER_HASHED, QCOM_IPA_SRAM_V6_FILTER,
        QCOM_IPA_SRAM_V4_ROUTE_HASHED,  QCOM_IPA_SRAM_V4_ROUTE,
        QCOM_IPA_SRAM_V6_ROUTE_HASHED,  QCOM_IPA_SRAM_V6_ROUTE,
        QCOM_IPA_SRAM_MODEM_HEADER,     QCOM_IPA_SRAM_MODEM_PROC_CTX,
        QCOM_IPA_SRAM_STATS_QUOTA_MODEM,
        QCOM_IPA_SRAM_STATS_FR,         QCOM_IPA_SRAM_MODEM,
        QCOM_IPA_SRAM_PDN_CONFIG
    };
    if (!ram || ((uintptr_t)ram & 3u) || bytes != QCOM_IPA_V55_SHARED_SIZE ||
        !qcom_ipa_v55_flavor_valid(flavor, shared))
        return -1;
    for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); ++i) {
        const unsigned word = starts[i] / 4u;
        for (unsigned k = 2u; k; --k) {
            if (install) ram[word - k] = 0xdeadbeefu;
            if (ram[word - k] != 0xdeadbeefu) return (int)((word - k) * 4u);
        }
    }
    return 0;
}

/* GSI 3.0 EE0 (AP) register offsets relative to QCOM_IPA_V55_GSI_BASE (0x03e04000).
 * Verified against torvalds/linux/drivers/net/ipa/reg/gsi_reg-v5.0.c (used for IPA v5.5). */
enum {
    QcomGsiStatus     = 0x25000,
    QcomGsiChCmd      = 0x25008,
    QcomGsiEvCmd      = 0x25010,
    QcomGsiParam2     = 0x25040,
    QcomGsiParam4     = 0x25050,
    QcomGsiTypeIrq    = 0x25080,
    QcomGsiTypeIrqMsk = 0x25088,
    QcomGsiChIrq      = 0x25090,
    QcomGsiChIrqMsk   = 0x25094,
    QcomGsiChClear    = 0x25098,
    QcomGsiEvIrq      = 0x2509c,
    QcomGsiEvIrqMsk   = 0x250a0,
    QcomGsiEvClear    = 0x250a4,
    QcomGsiIeobIrq    = 0x250a8,
    QcomGsiIeobIrqMsk = 0x250ac,
    QcomGsiIeobClear  = 0x250b0,
    QcomGsiTypeIeob   = 1u << 3,         /* gsi_reg.h enum gsi_irq_type_id GSI_IEOB */
    QcomGsiEvModt     = 32,              /* gsi.c GSI_EVT_RING_INT_MODT: 1 ms of the 32 kHz clock */
    QcomGsiGlobIrq    = 0x25200,
    QcomGsiErrorLog   = 0x25240
};

struct QcomGsiRing {
    uint32_t channel, endpoint, event, tx;
    uint32_t ch_context, ev_context, ch_db, ev_db;
    uint32_t transfer[4], completion[4];
};

/* AP EE0 GSI 3.0 rings on SM8550 IPA v5.5:
 *   0: CMD_TX  (ch=12, ep=14, tx=1)
 *   1: LAN_RX  (ch=13, ep=16, tx=0)
 *   2: WAN_TX  (ch=11, ep=2,  tx=1)
 *   3: WAN_RX  (ch=1,  ep=24, tx=0) */
static inline int qcom_gsi_ring(struct QcomGsiRing *out, unsigned index,
                                unsigned channels, unsigned events, uint32_t bytes)
{
    static const uint8_t pipes[4][3] = {
        { 12, QCOM_IPA_V55_EP_CMD_TX, 1 },
        { 13, QCOM_IPA_V55_EP_LAN_RX, 0 },
        { 11, QCOM_IPA_V55_EP_WAN_TX, 1 },
        {  1, QCOM_IPA_V55_EP_WAN_RX, 0 }
    };
    if (!out || index >= 4u || channels > 32u || events > 32u ||
        channels <= pipes[index][0] || events <= index || bytes < 0x8000u)
        return -1;
    const unsigned ch = pipes[index][0], tx = pipes[index][2];
    const uint32_t base = 0x20000000u + index * 0x2000u;
    const struct QcomGsiRing r = {
        ch, pipes[index][1], index, tx,
        0x14000u + ch * 128u, 0x1c000u + index * 128u,
        0x24000u + ch * 8u,   0x24800u + index * 8u,
        { 0x10000002u | (tx << 7), (index << 24) | 4096u, base, 0u },
        { 0x10000082u, 4096u, base + 4096u, 0u }
    };
    *out = r;
    return 0;
}

static inline unsigned qcom_gsi_state(uint32_t context)
{
    return (context >> 20) & 0xfu;
}

static inline uint32_t qcom_gsi_qos(const struct QcomGsiRing *r)
{
    const uint32_t weight = r->channel == 12u ? 15u : 1u;
    const uint32_t prefetch = (r->channel == 11u || r->channel == 1u)
        ? ((2u << 10) | (3u << 16)) : (1u << 10);
    return (1u << 24) | prefetch | weight;
}

static inline uint32_t qcom_gsi_event_prime(const struct QcomGsiRing *r)
{
    return r->completion[2] + r->completion[1] - 16u;
}

/* Compatibility aliases matching shared IPA helpers */
typedef struct QcomGsiRing MarbleGsiRing;
#define MGStatus    QcomGsiStatus
#define MGChCmd     QcomGsiChCmd
#define MGEvCmd     QcomGsiEvCmd
#define MGParam2    QcomGsiParam2
#define MGParam4    QcomGsiParam4
#define MGChClear   QcomGsiChClear
#define MGEvClear   QcomGsiEvClear
#define marble_gsi_ring        qcom_gsi_ring
#define marble_gsi_state       qcom_gsi_state
#define marble_gsi_qos         qcom_gsi_qos
#define marble_gsi_event_prime qcom_gsi_event_prime

#ifdef __cplusplus
}
#endif

#endif /* QCOM_IPA_V55_H */
