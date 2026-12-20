// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable SM8550 DSI0 TPG FIFO encoder, INTF_1 Tear-Check offsets, and Xiaomi 13 Pro (nuwa)
// Samsung E6 (qcom,mdss_dsi_m2_38_0c_0a_dsc_cmd) 120Hz DCS refresh-switch command tables.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nuwa_panel {

constexpr uint64_t kDsi0Base = 0x0ae94000ull;
constexpr uint32_t kDsi0Bytes = 0x1000u;

// SM8550 DSI 2.x controller registers (matches UniXNU-aston AstonPanel.cpp).
constexpr uint32_t kDsiHwVersion = 0x000u;
constexpr uint32_t kDsiCtrl = 0x004u;
constexpr uint32_t kDsiActiveV = 0x028u;
constexpr uint32_t kDsiDmaCtrl = 0x03cu;
constexpr uint32_t kDsiDmaLength = 0x04cu;
constexpr uint32_t kDsiTrigCtrl = 0x084u;
constexpr uint32_t kDsiSwTrigger = 0x090u;
constexpr uint32_t kDsiScheduleCtrl = 0x100u;
constexpr uint32_t kDsiScheduleCtrl2 = 0x104u;
constexpr uint32_t kDsiIntCtrl = 0x110u;
constexpr uint32_t kDsiTpgCtrl = 0x15cu;
constexpr uint32_t kDsiTpgInit = 0x17cu;
constexpr uint32_t kDsiTpgFifoReset = 0x1ecu;

constexpr uint32_t kDsiCtrlEnable = 1u << 0;
constexpr uint32_t kDsiCtrlVideo = 1u << 1;
constexpr uint32_t kDsiCtrlCommand = 1u << 2;

// Samsung E6 OLED (m2-38-0c-0a) DCS 0x51 is 12-bit linear DBV (0..0xfff, HBM above 0x7ff); cap normal slider at 0xbff (3071).
constexpr uint32_t kPanelMaxLevel = 0xbffu;
constexpr uint32_t kPanelDefaultLevel = 0x5ffu;

// MDSS (0xae00000) -> MDP (0xae01000) -> INTF_1 (DSI0) = 0xae36000.
constexpr uint64_t kIntf1Base = 0x0ae36000ull;
constexpr uint32_t kIntf1Bytes = 0x1000u;

// Linux drivers/gpu/drm/msm/disp/dpu1/dpu_hw_intf.c INTF_TEAR_* offsets.
constexpr uint32_t kTearVsyncSel = 0x280u;
constexpr uint32_t kTearCheckEn = 0x284u;
constexpr uint32_t kTearSyncCfgVsync = 0x288u;
constexpr uint32_t kTearSyncCfgHeight = 0x28cu;
constexpr uint32_t kTearWrCount = 0x290u;
constexpr uint32_t kTearVsyncInitVal = 0x294u;
constexpr uint32_t kTearIntCountVal = 0x298u;
constexpr uint32_t kTearSyncThresh = 0x29cu;
constexpr uint32_t kTearStartPos = 0x2a0u;
constexpr uint32_t kTearRdPtrIrq = 0x2a4u;
constexpr uint32_t kTearWrPtrIrq = 0x2a8u;
constexpr uint32_t kTearOutLineCount = 0x2acu;
constexpr uint32_t kTearLineCount = 0x2b0u;
constexpr uint32_t kTearAutorefresh = 0x2b4u;

constexpr uint32_t kVsyncCountMask = 0x7ffffu;

// SM8550 MDSS / DPU 9.0 CMD-mode INTF_1 TEAR RD_PTR VBlank IRQ (mainline Linux dpu_hw_interrupts.c + dpu_9_0_sm8550.h):
//   GIC_SPI 83 (INTID 115) -> MDSS_HW_INTR_STATUS (0x0ae00010, bit 0 = MDP)
//   MDP_INTF_REV_7xxx_TEAR_OFF(1) = 0x35800 w.r.t. MDP base 0x0ae01000 -> phys 0x0ae36800
//   EN=+0x800, STATUS=+0x804, CLEAR=+0x808 inside page 0x0ae36000; intr_tear_rd_ptr = BIT(2).
constexpr uint64_t kMdssBase = 0x0ae00000ull;
constexpr uint32_t kMdssSize = 0x2000u; /* 0x0ae00000 MDSS + 0x0ae01000 MDP top INTR regs */
constexpr uint32_t kMdssHwIntrStatus = 0x010u;
constexpr uint32_t kMdssIntrMdpBit = 1u << 0;
constexpr uint32_t kMdpIntrEnOff = 0x1010u;
constexpr uint32_t kMdpIntrClearOff = 0x1018u;
constexpr uint32_t kIntf1TearIntrEn = 0x800u;
constexpr uint32_t kIntf1TearIntrStatus = 0x804u;
constexpr uint32_t kIntf1TearIntrClear = 0x808u;
constexpr uint32_t kIntf1TearRdPtrBit = 1u << 2;
constexpr uint32_t kMdssGicIntid = 32u + 83u;

inline constexpr bool mdssStatusIsMdp(uint32_t status) {
    return (status & kMdssIntrMdpBit) != 0u;
}

inline constexpr bool tearStatusSawEvent(uint32_t status) {
    return (status & kIntf1TearRdPtrBit) != 0u;
}

inline constexpr uint32_t tearIrqEnableBits(uint32_t enableReg, bool enable) {
    return enable ? (enableReg | kIntf1TearRdPtrBit) : (enableReg & ~kIntf1TearRdPtrBit);
}

inline constexpr bool vblankSpuriousFault(uint32_t spurious) {
    return spurious > 256u;
}

inline uint32_t halveVsyncCount(uint32_t reg) {
    const uint32_t count = reg & kVsyncCountMask;
    if (count <= 1u) return reg;
    return (reg & ~kVsyncCountMask) | ((count / 2u) & kVsyncCountMask);
}

struct DcsCmd {
    uint8_t dt;
    uint8_t len;
    uint8_t data[16];
};

// MIPI DCS short write (0x05) command: display off (0x28), sleep in (0x10), sleep out (0x11), display on (0x29).
inline constexpr DcsCmd makeShortDcs(uint8_t code) {
    return DcsCmd{0x05u, 1u, {code}};
}

constexpr uint8_t kDcsDisplayOff = 0x28u;
constexpr uint8_t kDcsSleepIn = 0x10u;
constexpr uint8_t kDcsSleepOut = 0x11u;
constexpr uint8_t kDcsDisplayOn = 0x29u;

// Encodes one MIPI DCS packet into 32-bit TPG FIFO words (returns word count, 0 on error).
inline unsigned packDcsWords(const DcsCmd &cmd, uint32_t *outWords, unsigned maxWords) {
    if (!outWords || maxWords == 0 || cmd.len == 0 || cmd.len > sizeof(cmd.data)) return 0;
    if (cmd.dt == 0x05u) {
        if (cmd.len != 1u) return 0;
        outWords[0] = 0x80000000u | (0x05u << 16) | uint32_t(cmd.data[0]);
        return 1u;
    }
    if (cmd.dt == 0x15u) {
        if (cmd.len != 2u) return 0;
        outWords[0] = 0x80000000u | (0x15u << 16) | (uint32_t(cmd.data[1]) << 8) | uint32_t(cmd.data[0]);
        return 1u;
    }
    if (cmd.dt == 0x39u) {
        const unsigned payloadWords = (unsigned(cmd.len) + 3u) / 4u;
        const unsigned total = 1u + payloadWords;
        if (total > maxWords) return 0;
        outWords[0] = 0xc0000000u | (0x39u << 16) | uint32_t(cmd.len);
        for (unsigned w = 0; w < payloadWords; ++w) {
            const unsigned base = w * 4u;
            uint32_t word = 0;
            for (unsigned b = 0; b < 4u && base + b < cmd.len; ++b) {
                word |= uint32_t(cmd.data[base + b]) << (8u * b);
            }
            outWords[1u + w] = word;
        }
        return total;
    }
    return 0;
}

// Enable backlight dimming block control (WRCTRLD 0x53 = 0x20, BCTRL=1) per panel-m2-38-0c-0a.dtsi.
inline constexpr DcsCmd kWrctrldOn = {0x15, 2, {0x53, 0x20}};

// Build Samsung E6 MIPI DCS Write Display Brightness (0x51, big-endian 12-bit DBV 0..0xbff).
inline DcsCmd makeBrightnessCmd(uint32_t level) {
    const uint32_t clamped = level > kPanelMaxLevel ? kPanelMaxLevel : level;
    return {0x39, 3, {0x51, uint8_t((clamped >> 8) & 0xffu), uint8_t(clamped & 0xffu)}};
}

// LineageOS dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi timing@wqhd_120hz_index_01 FIX TE ON.
inline constexpr DcsCmd kFixTe120[] = {
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x15, 2, {0xB9, 0x41}},
    {0x39, 4, {0xB0, 0x00, 0x06, 0xB9}},
    {0x39, 7, {0xB9, 0x0C, 0x9E, 0x0C, 0x9E, 0x00, 0x1D}},
    {0x39, 2, {0xF7, 0x0F}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
};

// Manual mode locked to 120Hz (dtsi manual-mode sequence with 60 00 = 120Hz).
inline constexpr DcsCmd kManual120[] = {
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x39, 4, {0xB0, 0x00, 0x08, 0xCB}},
    {0x39, 2, {0xCB, 0x12}},
    {0x39, 3, {0xBD, 0x21, 0x82}},
    {0x39, 4, {0xB0, 0x00, 0x10, 0xBD}},
    {0x39, 2, {0xBD, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x21, 0xBD}},
    {0x39, 15, {0xBD, 0x03, 0x00, 0x06, 0x00, 0x09, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x15, 0x00, 0x21, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x61, 0xBD}},
    {0x39, 10, {0xBD, 0x04, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x10, 0x00, 0x74}},
    {0x39, 4, {0xB0, 0x00, 0x12, 0xBD}},
    {0x39, 2, {0xBD, 0x01}},
    {0x39, 4, {0xB0, 0x00, 0x16, 0xBD}},
    {0x39, 3, {0xBD, 0x00, 0x00}},
    {0x39, 2, {0xBD, 0x21}},
    {0x39, 2, {0x60, 0x00}},
    {0x39, 2, {0xF7, 0x0F}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
};

// Auto 120-60Hz timing switch sequence from dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi timing@wqhd_120hz_index_01.
inline constexpr DcsCmd kAuto120[] = {
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x39, 4, {0xB0, 0x00, 0x08, 0xCB}},
    {0x39, 2, {0xCB, 0x12}},
    {0x39, 3, {0xBD, 0x21, 0x02}},
    {0x39, 4, {0xB0, 0x00, 0x10, 0xBD}},
    {0x39, 2, {0xBD, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x21, 0xBD}},
    {0x39, 15, {0xBD, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x07, 0x00, 0x0B, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x61, 0xBD}},
    {0x39, 10, {0xBD, 0x01, 0x00, 0x02, 0x00, 0x03, 0x00, 0x04, 0x00, 0x1D}},
    {0x39, 4, {0xB0, 0x00, 0x12, 0xBD}},
    {0x39, 2, {0xBD, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x17, 0xBD}},
    {0x39, 2, {0xBD, 0x00}},
    {0x39, 2, {0xBD, 0x23}},
    {0x39, 4, {0xB0, 0x00, 0x14, 0xBD}},
    {0x39, 2, {0xBD, 0x01}},
    {0x39, 4, {0xB0, 0x00, 0x16, 0xBD}},
    {0x39, 3, {0xBD, 0x00, 0x00}},
    {0x39, 2, {0xF7, 0x0F}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
};

// Manual 60Hz timing switch sequence from dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi timing@wqhd_60hz_index_00
// (FIX TE OFF + Manual mode, 0x60 0x01 = 60Hz). Used by nuwa-panel-hz=122 below the 80-nit DBV threshold.
inline constexpr DcsCmd kManual60[] = {
    {0x39, 5, {0x2A, 0x00, 0x00, 0x05, 0x9F}},
    {0x39, 5, {0x2B, 0x00, 0x00, 0x0C, 0x7F}},
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x39, 2, {0xC3, 0x0C}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x15, 2, {0xB9, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x06, 0xB9}},
    {0x39, 7, {0xB9, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x39, 2, {0xF7, 0x0F}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
    {0x39, 3, {0xF0, 0x5A, 0x5A}},
    {0x39, 4, {0xB0, 0x00, 0x08, 0xCB}},
    {0x39, 2, {0xCB, 0x12}},
    {0x39, 3, {0xBD, 0x21, 0x82}},
    {0x39, 4, {0xB0, 0x00, 0x10, 0xBD}},
    {0x39, 2, {0xBD, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x21, 0xBD}},
    {0x39, 15, {0xBD, 0x03, 0x00, 0x06, 0x00, 0x09, 0x00, 0x0C, 0x00, 0x01, 0x00, 0x15, 0x00, 0x21, 0x00}},
    {0x39, 4, {0xB0, 0x00, 0x61, 0xBD}},
    {0x39, 10, {0xBD, 0x04, 0x00, 0x08, 0x00, 0x0C, 0x00, 0x10, 0x00, 0x74}},
    {0x39, 4, {0xB0, 0x00, 0x12, 0xBD}},
    {0x39, 2, {0xBD, 0x01}},
    {0x39, 4, {0xB0, 0x00, 0x16, 0xBD}},
    {0x39, 3, {0xBD, 0x00, 0x00}},
    {0x39, 2, {0xBD, 0x21}},
    {0x39, 2, {0x60, 0x01}},
    {0x39, 2, {0xF7, 0x0F}},
    {0x39, 3, {0xF0, 0xA5, 0xA5}},
};

// nuwa-sm8550-sde-display-mtp.dtsi mi,panel-1920pwm-dbv-threshold = <328> (80 nit):
// below this DBV the panel uses the 16-pulse gamma / 1920 Hz PWM path, so peak refresh is
// gated down to 60Hz to avoid low-brightness flicker (matches FrameworkResOverlayNuwa).
constexpr uint32_t kPeakRefreshDbvThreshold = 328u;

inline constexpr bool wantsPeakRefresh(uint32_t level) {
    return level > kPeakRefreshDbvThreshold;
}

}  // namespace nuwa_panel
