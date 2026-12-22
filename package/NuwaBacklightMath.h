// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable brightness scale and slider mapping math for package/AppleARMBacklight.cpp.
// Kept free of IOKit headers so the host tests can compile the exact kernel helpers.
#pragma once

#include <stdint.h>

// The range CoreBrightness works in. The top level stands for kMaxNits: the panel's luminance has not been measured, so these set the slider's
// scale, not an absolute brightness. The mid sample is derived from the slider curve (midCurveNits()) so the marketing table, calibration
// parameters and the panel scale agree instead of assuming CoreBrightness's 140-nit default.
constexpr uint32_t kMinNits = 2, kMaxNits = 500;
constexpr uint32_t kMaxLevel = 2047, kPanelMinLevel = 4, kPanelMaxLevel = 0x7ff, kPanelDefaultLevel = 0x280;
constexpr uint32_t kPanelLevels = kPanelMaxLevel - kPanelMinLevel, kPanelNitRange = kMaxNits - kMinNits;

inline uint32_t maxLevel(bool panel) {return panel ? kPanelMaxLevel : kMaxLevel;}

// Linear slider scale (matches CoreBrightness's linear slider * maxLevel deviceBrightness):
// maps normalized t in [0..65536] uniformly onto [kPanelMinLevel..kPanelMaxLevel]
// (4..2047, 2..500 nits) with no cubic/gamma compression at the low end.
inline uint32_t curveLevel(uint32_t t) {
    if (t > 65536u) t = 65536u;
    const uint32_t level = kPanelMinLevel + (uint32_t)(((uint64_t)t * kPanelLevels + 32768ull) >> 16);
    return level < kPanelMinLevel ? kPanelMinLevel : level > kPanelMaxLevel ? kPanelMaxLevel : level;
}

// CoreBrightness slider position (0..65535) to the same panel level range, uniformly spaced.
inline uint32_t levelForSlider(uint32_t position) {
    if (position > 65535u) position = 65535u;
    const uint32_t level = kPanelMinLevel + (uint32_t)(((uint64_t)position * kPanelLevels + 32767ull) / 65535ull);
    return level < kPanelMinLevel ? kPanelMinLevel : level > kPanelMaxLevel ? kPanelMaxLevel : level;
}

// Linear gPanel luminance scale shared by publish() and levelFromNits(): levels [kPanelMinLevel..kPanelMaxLevel]
// (4..2047) map onto [kMinNits..kMaxNits] (2..500 nits), clamped at both ends. KTZ8866 keeps its own 0..kMaxNits scale.
inline uint32_t panelMilliNits(uint32_t value) {
    if (value <= kPanelMinLevel) return kMinNits * 1000u;
    if (value >= kPanelMaxLevel) return kMaxNits * 1000u;
    const uint64_t num = (uint64_t)(value - kPanelMinLevel) * kPanelNitRange * 1000ull;
    return kMinNits * 1000u + (uint32_t)((2ull * num + kPanelLevels) / (2ull * kPanelLevels));
}
inline uint32_t panelNitsFixed(uint32_t value) {
    if (value <= kPanelMinLevel) return kMinNits << 16;
    if (value >= kPanelMaxLevel) return kMaxNits << 16;
    const uint64_t num = (uint64_t)(value - kPanelMinLevel) * kPanelNitRange * 65536ull;
    return (uint32_t)(kMinNits << 16) + (uint32_t)((2ull * num + kPanelLevels) / (2ull * kPanelLevels));
}
// Inverse of panelMilliNits()/publish() for signed 16.16 nits (0/negative keeps the stale-zero/off path).
inline uint32_t panelLevelForNits(int32_t fixed) {
    if (fixed <= 0) return 0;
    const int64_t minFixed = (int64_t)kMinNits << 16;
    const int64_t maxFixed = (int64_t)kMaxNits << 16;
    if (fixed <= minFixed) return kPanelMinLevel;
    if (fixed >= maxFixed) return kPanelMaxLevel;
    const uint64_t num = (uint64_t)(fixed - minFixed) * kPanelLevels;
    const uint64_t den = (uint64_t)(maxFixed - minFixed);
    const uint32_t level = kPanelMinLevel + (uint32_t)((2ull * num + den) / (2ull * den));
    return level > kPanelMaxLevel ? kPanelMaxLevel : level;
}
// The slider curve's midpoint (t = 0.5) on that scale, for the marketing table and calibration keys.
inline uint32_t midCurveNitsFixed() {return panelNitsFixed(curveLevel(32768u));}
inline uint32_t midCurveNits() {return (midCurveNitsFixed() + 32768u) >> 16;}

// Level for signed 16.16 nits: exact inverse of publish()/panelMilliNits() on the panel's linear scale;
// KTZ8866 (non-gPanel) keeps its proportional 0..kMaxNits path unchanged.
inline uint32_t levelFromNits(bool panel, int32_t fixed) {
    if (panel) return panelLevelForNits(fixed);
    if (fixed <= 0) return 0;
    const uint64_t scale = (uint64_t)kMaxNits << 16;
    const uint64_t scaled = ((uint64_t)fixed * kMaxLevel + scale / 2) / scale;
    return scaled < 1 ? 1 : scaled > kMaxLevel ? kMaxLevel : (uint32_t)scaled;
}
