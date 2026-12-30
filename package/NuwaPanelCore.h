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
constexpr uint32_t kDsiStatus = 0x008u;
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
constexpr uint32_t kDsiDmaSchedule = 0x390u;

constexpr uint32_t kDsiCtrlEnable = 1u << 0;
constexpr uint32_t kDsiCtrlVideo = 1u << 1;
constexpr uint32_t kDsiCtrlCommand = 1u << 2;
constexpr uint32_t kDsiStatusDmaBusy = 1u << 1;
constexpr uint32_t kDsiIntDmaDone = 1u << 0;
constexpr uint32_t kDsiIntError = 1u << 24;
// DSI_INT_CTRL mixes write-1-to-clear status bits with enables; mask these before writing back.
constexpr uint32_t kDsiIntStatusBits = 0x55115501u;

// Value to write back to DSI_INT_CTRL to clear every set W1C status/error bit while
// preserving enable/configuration bits outside kDsiIntStatusBits (1 clears a W1C bit).
inline constexpr uint32_t dsiIntW1cAck(uint32_t status) {
    return (status & ~kDsiIntStatusBits) | (status & kDsiIntStatusBits);
}

inline constexpr bool dsiIntHasError(uint32_t status) {
    return (status & kDsiIntError) != 0u;
}

// Samsung E6 OLED (m2-38-0c-0a) normal-mode DBV range: nuwa-sde-display-mtp.dtsi bl-min-level = <4>,
// dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi fac-bl-max-level = <2047> (~500 nits normal ceiling; above 0x7ff requires HBM).
constexpr uint32_t kPanelMinLevel = 4u;
constexpr uint32_t kPanelMaxLevel = 0x7ffu;
constexpr uint32_t kPanelDefaultLevel = 0x280u;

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

// Build Samsung E6 MIPI DCS Write Display Brightness (0x51, big-endian 12-bit DBV 0..0x7ff).
// Preserves 0 for standby (makeBrightnessCmd(0) sends 0x51 0x00 0x00).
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

// Samsung E6 M2 genuine AOD low-power ("doze LBM") sequences, copied byte-for-byte from the
// phone's Android DTBO (m2_38_0c_0a_dsc_cmd, timing@wqhd_120hz_index_01):
//   mi,mdss-dsi-doze-lbm-command       (57 B, 6 DCS commands)
//   mi,mdss-dsi-doze-lbm-nolp-command  (141 B, 13 DCS commands)
// The 0x51 0x07 0x0A write is mi,normal-to-aod-doze-51reg-update-value (0x70A) and the
// steady AOD brightness is mi,doze-lbm-dbv-level = 0x14 (20, ~5 nits). The exit table
// also restores the 16-pulse EM pattern for low DBV. Do not alias these with the normal
// 120Hz timing tables above; they are only valid while the panel is already awake.
constexpr uint32_t kNormalToAodTransitionDbv = 0x70Au;
constexpr uint32_t kDozeLbmDbv = 0x14u;
constexpr uint32_t kDozeHbmDbv = 0xF5u;

inline constexpr DcsCmd kDozeLbmEnter[] = {
    {0x39u, 3u, {0x51u, 0x07u, 0x0Au}},
    {0x39u, 3u, {0xF0u, 0x5Au, 0x5Au}},
    {0x39u, 2u, {0xBBu, 0x31u}},
    {0x39u, 2u, {0xF7u, 0x0Fu}},
    {0x39u, 2u, {0x53u, 0x24u}},
    {0x39u, 3u, {0x51u, 0x00u, 0xF6u}},
};

inline constexpr DcsCmd kDozeLbmExit[] = {
    {0x39u, 2u, {0x53u, 0x20u}},
    {0x39u, 3u, {0x51u, 0x00u, 0x14u}},
    {0x39u, 3u, {0xF0u, 0x5Au, 0x5Au}},
    {0x39u, 4u, {0xB0u, 0x03u, 0x37u, 0x65u}},
    {0x15u, 2u, {0x65u, 0x04u}},
    {0x39u, 3u, {0xBDu, 0x21u, 0x8Fu}},
    {0x39u, 4u, {0xB0u, 0x00u, 0x21u, 0xBDu}},
    {0x39u, 15u, {0xBDu, 0x10u, 0x00u, 0x20u, 0x00u, 0x30u, 0x00u, 0x40u, 0x00u, 0x05u, 0x00u, 0x70u, 0x00u, 0xB0u, 0x00u}},
    {0x39u, 4u, {0xB0u, 0x00u, 0x0Cu, 0x63u}},
    {0x39u, 2u, {0x63u, 0x20u}},
    {0x39u, 3u, {0xBDu, 0x21u, 0x8Fu}},
    {0x15u, 2u, {0xF7u, 0x0Fu}},
    {0x39u, 3u, {0xF0u, 0xA5u, 0xA5u}},
};

// nuwa-sm8550-sde-display-mtp.dtsi mi,panel-1920pwm-dbv-threshold = <328> (80 nit):
// below this DBV the panel uses the 16-pulse gamma / 1920 Hz PWM path, so peak refresh is
// gated down to 60Hz to avoid low-brightness flicker (matches FrameworkResOverlayNuwa).
constexpr uint32_t kPeakRefreshDbvThreshold = 328u;
constexpr uint32_t kEm16PulseEnterDbv = 325u;
constexpr uint32_t kEm16PulseExitDbv = 336u;

// M2_PANEL_PA (dsi_panel.c): clamp normal DBV to [kPanelMinLevel..kPanelMaxLevel] (preserving 0 = off)
// and skip the Samsung E6 326..331 EM-cycle transition deadband.
inline constexpr uint32_t sanitizeDbv(uint32_t level) {
    if (level == 0u) return 0u;
    if (level < kPanelMinLevel) level = kPanelMinLevel;
    if (level > kPanelMaxLevel) level = kPanelMaxLevel;
    if (level >= 329u && level <= 331u) return 332u;
    if (level >= 326u && level <= 328u) return 325u;
    return level;
}

// Nonzero awake DBV clamp for standalone wake brightness/EM16 writes.
inline constexpr uint32_t sanitizeAwakeDbv(uint32_t level) {
    const uint32_t sanitized = sanitizeDbv(level);
    return sanitized == 0u ? kPanelMinLevel : sanitized;
}

inline constexpr bool panelModeUsesEm16(uint32_t mode) {
    return mode == 120u || mode == 121u;
}

// Retry the 120Hz timing switch when the probe failed or never applied FIX TE + manual/auto mode.
// mode 122 at low brightness intentionally clears gFixTeApplied (Manual 60Hz), so only retry a
// requested 120/121 when the applied mode is unset or already that same mode.
inline constexpr bool shouldRetryPanelTiming(uint32_t appliedMode, uint32_t requestedMode, bool fixTeApplied) {
    if (fixTeApplied) return false;
    if (appliedMode == 0u) return requestedMode == 120u || requestedMode == 121u || requestedMode == 122u;
    return (appliedMode == 120u || appliedMode == 121u) && appliedMode == requestedMode;
}

// Hysteresis state machine for 16-pulse 1920 Hz PWM (prevState: -1 unknown, 0 = 3-pulse, 1 = 16-pulse).
inline constexpr bool wantsEm16Pulse(int prevState, uint32_t level) {
    if (prevState < 0) return level <= kPeakRefreshDbvThreshold;
    if (prevState != 0) return level < kEm16PulseExitDbv;
    return level <= kEm16PulseEnterDbv;
}

// The FIX TE + Manual/Auto 120 timing sequences leave the panel in 3-pulse mode; a
// wake path that wants 16-pulse must send the full EM-cycle sequence and record state 1.
inline constexpr int em16PulseStateAfterWake(uint32_t mode, uint32_t level) {
    if (!panelModeUsesEm16(mode)) return -1;
    return wantsEm16Pulse(0, level) ? 1 : 0;
}

// Build atomic 12-command EM-cycle 16-pulse / 3-pulse + 0x51 DBV + F7 latch sequence
// per dsi-panel-m2-38-0c-0a-dsc-cmd.dtsi:1033-1065 and mi_dsi_panel.c:5114-5137.
inline unsigned buildEmCycle16PulseCmds(bool enable16, bool manualMode, uint32_t level, DcsCmd out[12]) {
    uint32_t clamped = sanitizeDbv(level);
    if (clamped == 0u) clamped = kPanelMinLevel;
    const uint8_t bdMode = uint8_t((manualMode ? 0x80u : 0x00u) | (enable16 ? 0x0fu : 0x02u));
    const uint8_t reg65 = enable16 ? 0x04u : 0x01u;

    out[0] = {0x39u, 3u, {0xF0u, 0x5Au, 0x5Au}};
    out[1] = {0x39u, 3u, {0xBDu, 0x21u, bdMode}};
    out[2] = {0x39u, 4u, {0xB0u, 0x00u, 0x21u, 0xBDu}};
    if (!manualMode) {
        out[3] = {0x39u, 15u, {0xBDu, 0x01u, 0x00u, 0x02u, 0x00u, 0x03u, 0x00u, 0x04u,
                               0x00u, 0x05u, 0x00u, 0x07u, 0x00u, 0x0Bu, 0x00u}};
    } else if (enable16) {
        out[3] = {0x39u, 15u, {0xBDu, 0x10u, 0x00u, 0x20u, 0x00u, 0x30u, 0x00u, 0x40u,
                               0x00u, 0x05u, 0x00u, 0x70u, 0x00u, 0xB0u, 0x00u}};
    } else {
        out[3] = {0x39u, 15u, {0xBDu, 0x03u, 0x00u, 0x06u, 0x00u, 0x09u, 0x00u, 0x0Cu,
                               0x00u, 0x01u, 0x00u, 0x15u, 0x00u, 0x21u, 0x00u}};
    }
    out[4] = {0x39u, 4u, {0xB0u, 0x00u, 0x0Cu, 0x63u}};
    out[5] = {0x39u, 2u, {0x63u, 0x20u}};
    out[6] = {0x39u, 4u, {0xB0u, 0x03u, 0x37u, 0x65u}};
    out[7] = {0x15u, 2u, {0x65u, reg65}};
    out[8] = {0x39u, 3u, {0xBDu, 0x21u, bdMode}};
    out[9] = makeBrightnessCmd(clamped);
    out[10] = {0x15u, 2u, {0xF7u, 0x0Fu}};
    out[11] = {0x39u, 3u, {0xF0u, 0xA5u, 0xA5u}};
    return 12u;
}

inline constexpr bool wantsPeakRefresh(uint32_t level) {
    return level > kPeakRefreshDbvThreshold;
}

}  // namespace nuwa_panel
