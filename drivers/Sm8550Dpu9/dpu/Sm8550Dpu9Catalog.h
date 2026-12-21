// SPDX-License-Identifier: BSD-2-Clause-Patent
// Hardware catalog constants for Qualcomm SM8550 (Kalama) MDSS / DPU 9.0.
// Strictly SM8550 DPU 9.0 (VIG0..3 @ 0x4000, DMA0..5 @ 0x24000, CTL0..3 @ 0x15000,
// INTF_1 @ 0x35000, INTF_2 @ 0x36000, single WB_2 @ 0x65000, QSEED4 v3.2 0x3002,
// UBWC 4.0, SM8550 DISP_CC).
#pragma once

#include <stdint.h>

namespace sm8550_dpu9 {

// ---------------------------------------------------------------------------
// MDSS & MDP physical regions (SM8550)
// ---------------------------------------------------------------------------
constexpr uint32_t kMdssPhysBase        = 0x0ae00000u;
constexpr uint32_t kMdssRegionSize      = 0x00001000u;
constexpr uint32_t kMdpPhysBase         = 0x0ae01000u;
constexpr uint32_t kMdpRegionSize       = 0x0008f000u;

constexpr uint32_t kDpuMajorVersion     = 9u;
constexpr uint32_t kDpuMinorVersion     = 0u;

// MDSS_TOP register offsets (MDSS-relative)
constexpr uint32_t kMdssHwVersion       = 0x0000u;
constexpr uint32_t kMdssHwIntrStatus    = 0x0010u;
constexpr uint32_t kMdssUbwcStatic      = 0x0058u;
constexpr uint32_t kMdssUbwcCtrl2       = 0x0150u;
constexpr uint32_t kMdssUbwcPredMode    = 0x0154u;

// MDP_TOP register offsets (MDP-relative)
constexpr uint32_t kMdpHwVersion        = 0x0000u;
constexpr uint32_t kMdpIntrEn           = 0x0010u;
constexpr uint32_t kMdpIntrStatus       = 0x0014u;
constexpr uint32_t kMdpIntrClear        = 0x0018u;

// ---------------------------------------------------------------------------
// SSPP (VIG0..3, DMA0..5) MDP-relative bases (SM8550 DPU 9.0)
// ---------------------------------------------------------------------------
constexpr unsigned kVigCount            = 4u;
constexpr unsigned kDmaCount            = 6u;
constexpr unsigned kPipeCount           = kVigCount + kDmaCount; // 10 pipes
constexpr uint32_t kVigBase             = 0x04000u;
constexpr uint32_t kDmaBase             = 0x24000u;
constexpr uint32_t kSsppStride          = 0x02000u;
constexpr uint32_t kMaxSsppLineWidth    = 5120u; // 0x1400

// SSPP sub-block offsets (pipe-relative)
constexpr uint32_t kSsppSrcSize         = 0x0000u;
constexpr uint32_t kSsppSrcImgSize      = 0x0004u;
constexpr uint32_t kSsppSrcXy           = 0x0008u;
constexpr uint32_t kSsppOutSize         = 0x000cu;
constexpr uint32_t kSsppOutXy           = 0x0010u;
constexpr uint32_t kSsppSrc0Addr        = 0x0014u;
constexpr uint32_t kSsppSrc1Addr        = 0x0018u;
constexpr uint32_t kSsppSrc2Addr        = 0x001cu;
constexpr uint32_t kSsppSrc3Addr        = 0x0020u;
constexpr uint32_t kSsppSrcYstride0     = 0x0024u;
constexpr uint32_t kSsppSrcYstride1     = 0x0028u;
constexpr uint32_t kSsppSrcFormat       = 0x0030u;
constexpr uint32_t kSsppSrcUnpackPat    = 0x0034u;
constexpr uint32_t kSsppSrcOpMode       = 0x0038u;
constexpr uint32_t kSsppUbwcStaticCtrl  = 0x0044u;
constexpr uint32_t kSsppFetchConfig     = 0x0048u;
constexpr uint32_t kSsppCdpCntl         = 0x0134u;
constexpr uint32_t kSsppUbwcErrorStatus = 0x0138u;
constexpr uint32_t kSsppFp16Rec0Offset  = 0x0200u;
constexpr uint32_t kSsppFp16Rec1Offset  = 0x0280u;
constexpr uint32_t kSsppQseed4Offset    = 0x0a00u;
constexpr uint32_t kSsppQseed4OpMode    = 0x0a04u;
constexpr uint32_t kSsppCsc10Offset     = 0x1a00u;
constexpr uint32_t kSsppCsc10CoeffBase  = 0x1a04u;

constexpr uint32_t kQseed4Version       = 0x3002u; // QSEED4 v3.2

constexpr uint32_t vigBase(unsigned i) { return kVigBase + i * kSsppStride; }
constexpr uint32_t dmaBase(unsigned i) { return kDmaBase + i * kSsppStride; }
constexpr uint32_t ssppBase(unsigned pipe) {
    return pipe < kVigCount ? vigBase(pipe) : dmaBase(pipe - kVigCount);
}

// ---------------------------------------------------------------------------
// CTL0..3 (MDP-relative, SM8550 DPU 9.0)
// ---------------------------------------------------------------------------
constexpr unsigned kCtlCount            = 4u;
constexpr uint32_t kCtlBase             = 0x15000u;
constexpr uint32_t kCtlStride           = 0x01000u;
constexpr uint32_t kCtlLayer0           = 0x0000u;
constexpr uint32_t kCtlFlush            = 0x0018u;
constexpr uint32_t kCtlStart            = 0x001cu;
constexpr uint32_t kCtlLayerExt0        = 0x0040u;
constexpr uint32_t kCtlLayerExt1        = 0x0070u;
constexpr uint32_t kCtlLayerExt2        = 0x00a0u;
constexpr uint32_t kCtlLayerExt3        = 0x00b0u;
constexpr uint32_t kCtlFetchPipeActive  = 0x00fcu;
constexpr uint32_t kCtlDsppFlushBase    = 0x013cu;

constexpr uint32_t ctlBase(unsigned n) { return kCtlBase + n * kCtlStride; }

// ---------------------------------------------------------------------------
// Layer Mixers, DSPP, PingPong, Interfaces, and Single Writeback WB_2
// ---------------------------------------------------------------------------
constexpr unsigned kLmCount             = 6u;
constexpr uint32_t kLmBase              = 0x44000u;
constexpr uint32_t kLmStride            = 0x01000u;
constexpr uint32_t kLmOpMode            = 0x0000u;
constexpr uint32_t kLmOutSize           = 0x0004u;
constexpr uint32_t kLmBorderColor0      = 0x0008u;
constexpr uint32_t kLmBorderColor1      = 0x0010u;

constexpr unsigned kDsppCount           = 4u;
constexpr uint32_t kDsppBase            = 0x54000u;
constexpr uint32_t kDsppStride          = 0x01000u;
constexpr uint32_t kDsppPaOffset        = 0x0800u;
constexpr uint32_t kDsppPaDitherOffset  = 0x082cu;
constexpr uint32_t kDsppIgcOffset       = 0x1260u;
constexpr uint32_t kDsppPccOffset       = 0x1700u;
constexpr uint32_t kDsppGcOffset        = 0x17c0u;

constexpr unsigned kPpCount             = 8u;
constexpr uint32_t kPpBase              = 0x69000u;
constexpr uint32_t kPpStride            = 0x01000u;
constexpr uint32_t kPpDitherOffset      = 0x00e0u;

constexpr uint32_t kIntf0Base           = 0x34000u; // DP0
constexpr uint32_t kIntf1Base           = 0x35000u; // DSI0
constexpr uint32_t kIntf2Base           = 0x36000u; // DSI1
constexpr uint32_t kIntf3Base           = 0x37000u; // DP1
constexpr uint32_t kIntfStride          = 0x01000u;

// SM8550 DPU 9.0 has a SINGLE writeback block (WB_2).
constexpr unsigned kWbCount             = 1u;
constexpr uint32_t kWb2Base             = 0x65000u;

constexpr uint32_t lmBase(unsigned n)   { return kLmBase + n * kLmStride; }
constexpr uint32_t dsppBase(unsigned n) { return kDsppBase + n * kDsppStride; }
constexpr uint32_t ppBase(unsigned n)   { return kPpBase + n * kPpStride; }

// ---------------------------------------------------------------------------
// SM8550 DSI hosts (DSI PHY v4.3)
// ---------------------------------------------------------------------------
constexpr uint32_t kDsi0PhysBase        = 0x0ae94000u;
constexpr uint32_t kDsi0PhyPhysBase     = 0x0ae94400u;
constexpr uint32_t kDsi1PhysBase        = 0x0ae96000u;
constexpr uint32_t kDsi1PhyPhysBase     = 0x0ae96400u;
constexpr uint32_t kDsiPhyVersionMajor  = 4u;
constexpr uint32_t kDsiPhyVersionMinor  = 3u;

// ---------------------------------------------------------------------------
// SM8550 DISP_CC (0x0af00000)
// ---------------------------------------------------------------------------
constexpr uint32_t kDispCcPhysBase      = 0x0af00000u;
constexpr uint32_t kDispCcRegionSize    = 0x00020000u;
constexpr uint32_t kDispCcPclk0Cbcr     = 0x8018u;
constexpr uint32_t kDispCcPclk1Cbcr     = 0x801cu;
constexpr uint32_t kDispCcByte0Cbcr     = 0x8028u;
constexpr uint32_t kDispCcMdpCmdRcgr    = 0x802cu;
constexpr uint32_t kDispCcMdpCfgRcgr    = 0x8030u;
constexpr uint32_t kDispCcByte1Cbcr     = 0x8044u;
constexpr uint32_t kDispCcMdpCbcr       = 0x8050u;
constexpr uint32_t kDispCcVsyncCbcr     = 0x8074u;
constexpr uint32_t kDispCcAhbCbcr       = 0x8078u;
constexpr uint32_t kDispCcCoreGdscr     = 0x80c0u;
constexpr uint32_t kDispCcInt2Gdscr     = 0x80d8u;

// ---------------------------------------------------------------------------
// UBWC 4.0 configuration (MDSS+0x58 readback + FDT highest_bank_bit)
// ---------------------------------------------------------------------------
constexpr uint32_t kUbwcVersion         = 0x40000000u; // UBWC 4.0
constexpr uint32_t kUbwcMinAccLength    = 32u;
constexpr uint32_t kUbwcDefaultSwizzle  = 6u;
constexpr uint32_t kUbwcDefaultHbb      = 16u;

struct UbwcConfig {
    uint32_t version;
    uint32_t highestBankBit; // 14..16 (LPDDR5x rank-dependent; typically 15 or 16)
    uint32_t swizzle;        // 6 for SM8550 UBWC 4.0
    uint32_t bankSpread;     // 1 enabled
    uint32_t macrotileMode;  // 1 for UBWC 4.0
    uint32_t minAccLength;   // 32 bytes
};

// Decode highest_bank_bit from MDSS_UBWC_STATIC (MDSS + 0x58):
// Bits [10:8] encode (highest_bank_bit - 13) when non-zero; returns 0 if unset/invalid.
constexpr uint32_t decodeHighestBankBitFromMdss58(uint32_t mdss58) {
    const uint32_t enc = (mdss58 >> 8) & 0x7u;
    return (enc >= 1u && enc <= 4u) ? (enc + 13u) : 0u;
}

// Resolve effective SM8550 UBWC 4.0 configuration:
// 1. Prefer valid FDT `highest_bank_bit` (14..16) if provided by bootloader/FDT.
// 2. Otherwise read live bootloader-programmed `MDSS + 0x58`.
// 3. Fallback to SM8550 default (16).
constexpr UbwcConfig resolveUbwcConfig(uint32_t mdss58, uint32_t fdtHbb = 0u) {
    const uint32_t hwHbb = decodeHighestBankBitFromMdss58(mdss58);
    const uint32_t hbb = (fdtHbb >= 14u && fdtHbb <= 16u) ? fdtHbb :
                         (hwHbb >= 14u && hwHbb <= 16u) ? hwHbb : kUbwcDefaultHbb;
    return {kUbwcVersion, hbb, kUbwcDefaultSwizzle, 1u, 1u, kUbwcMinAccLength};
}

// Encode MDSS_UBWC_STATIC (MDSS + 0x58) register word for SM8550 UBWC 4.0.
constexpr uint32_t encodeMdssUbwcStatic(const UbwcConfig &cfg) {
    const uint32_t hbbEnc = (cfg.highestBankBit >= 13u && cfg.highestBankBit <= 17u)
                                ? (cfg.highestBankBit - 13u) : 3u;
    const uint32_t malEnc = (cfg.minAccLength == 64u) ? 1u : 0u;
    return ((cfg.swizzle & 0x7u) << 0) |
           ((cfg.bankSpread & 0x1u) << 4) |
           ((hbbEnc & 0x7u) << 8) |
           ((cfg.macrotileMode & 0x1u) << 12) |
           ((malEnc & 0x1u) << 16);
}

// Compile-time guard against SM8650 DPU 10.0 constant contamination.
static_assert(kMdssPhysBase == 0x0ae00000u && kMdpPhysBase == 0x0ae01000u, "SM8550 MDSS/MDP base");
static_assert(kVigBase == 0x04000u && kDmaBase == 0x24000u, "SM8550 DPU 9.0 SSPP bases");
static_assert(kCtlBase == 0x15000u, "SM8550 DPU 9.0 CTL0 base");
static_assert(kIntf1Base == 0x35000u && kIntf2Base == 0x36000u, "SM8550 DSI0/DSI1 INTF bases");
static_assert(kWbCount == 1u && kWb2Base == 0x65000u, "SM8550 single WB_2");
static_assert(kQseed4Version == 0x3002u, "SM8550 QSEED4 v3.2");

} // namespace sm8550_dpu9
