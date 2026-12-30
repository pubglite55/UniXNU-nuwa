// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure C perceptual brightness curve for Xiaomi 13 Pro (nuwa) Samsung E6 OLED.
// Integer-only (no float, safe under -mgeneral-regs-only in XNU kernel and ASan+UBSan on host).
//
// Maps CoreBrightness logical level [4..2047] (0 stays strictly 0) to physical DCS 0x51 DBV
// [4..2047] using a 33-point Q16 lookup table with linear segment interpolation (error < 1 DBV).
// AppleARMBacklight::publishCalibration() exposes the linear midpoint (251 nits) so CoreBrightness
// does not stack a second gamma curve on top of ours.
#ifndef NUWA_BACKLIGHT_CURVE_H
#define NUWA_BACKLIGHT_CURVE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_BL_MIN_LEVEL        4u
#define NUWA_BL_MAX_LEVEL        2047u
#define NUWA_BL_SPAN             (NUWA_BL_MAX_LEVEL - NUWA_BL_MIN_LEVEL) /* 2043 */
#define NUWA_BL_MIN_NITS         2u
#define NUWA_BL_LEGACY_MID_NITS  140u
#define NUWA_BL_LINEAR_MID_NITS  251u
#define NUWA_BL_MAX_NITS         500u

enum nuwa_bl_curve_mode {
    NUWA_BL_CURVE_LINEAR   = 0u, /* Identity fallback (gamma 1.0) */
    NUWA_BL_CURVE_GAMMA_20 = 1u, /* Exact quadratic t^2 */
    NUWA_BL_CURVE_GAMMA_22 = 2u, /* Default perceptual gamma 2.2 */
    NUWA_BL_CURVE_GAMMA_24 = 3u, /* Stronger low-end finesse gamma 2.4 */
    NUWA_BL_CURVE_DEFAULT  = NUWA_BL_CURVE_GAMMA_22,
};

static const uint32_t kNuwaBlLutGamma22[33] = {
    0u, 32u, 147u, 359u, 676u, 1104u, 1648u, 2314u,
    3104u, 4022u, 5072u, 6255u, 7574u, 9033u, 10632u, 12375u,
    14263u, 16298u, 18482u, 20817u, 23303u, 25944u, 28740u, 31692u,
    34803u, 38073u, 41504u, 45097u, 48854u, 52775u, 56861u, 61115u,
    65536u
};

static const uint32_t kNuwaBlLutGamma24[33] = {
    0u, 16u, 84u, 223u, 446u, 761u, 1179u, 1707u,
    2353u, 3121u, 4019u, 5052u, 6225u, 7544u, 9012u, 10635u,
    12417u, 14361u, 16473u, 18755u, 21213u, 23848u, 26665u, 29667u,
    32857u, 36239u, 39816u, 43591u, 47566u, 51746u, 56132u, 60728u,
    65536u
};

static inline uint32_t nuwa_bl_curve_sanitize_mode(uint32_t raw_mode) {
    return (raw_mode <= (uint32_t)NUWA_BL_CURVE_GAMMA_24) ? raw_mode : (uint32_t)NUWA_BL_CURVE_DEFAULT;
}

static inline uint32_t nuwa_bl_curve_mid_nits(uint32_t raw_mode) {
    const uint32_t mode = nuwa_bl_curve_sanitize_mode(raw_mode);
    return (mode == NUWA_BL_CURVE_LINEAR) ? NUWA_BL_LEGACY_MID_NITS : NUWA_BL_LINEAR_MID_NITS;
}

static inline uint32_t nuwa_bl_curve_eval_lut_q16(const uint32_t lut[33], uint32_t t_q16) {
    if (t_q16 == 0u) return 0u;
    if (t_q16 >= 65536u) return 65536u;
    const uint32_t idx = t_q16 >> 11;        /* 0..31 (segment width = 2048) */
    const uint32_t frac = t_q16 & 2047u;     /* 0..2047 */
    const uint32_t y0 = lut[idx];
    const uint32_t y1 = lut[idx + 1u];
    return y0 + (uint32_t)((((uint64_t)(y1 - y0) * (uint64_t)frac) + 1024ull) >> 11);
}

static inline uint32_t nuwa_bl_curve_eval_q16(uint32_t t_q16, uint32_t raw_mode) {
    if (t_q16 == 0u) return 0u;
    if (t_q16 >= 65536u) return 65536u;
    const uint32_t mode = nuwa_bl_curve_sanitize_mode(raw_mode);
    switch (mode) {
    case NUWA_BL_CURVE_LINEAR:
        return t_q16;
    case NUWA_BL_CURVE_GAMMA_20:
        return (uint32_t)((((uint64_t)t_q16 * (uint64_t)t_q16) + 32768ull) >> 16);
    case NUWA_BL_CURVE_GAMMA_24:
        return nuwa_bl_curve_eval_lut_q16(kNuwaBlLutGamma24, t_q16);
    case NUWA_BL_CURVE_GAMMA_22:
    default:
        return nuwa_bl_curve_eval_lut_q16(kNuwaBlLutGamma22, t_q16);
    }
}

static inline uint32_t nuwa_bl_curve_map(uint32_t logical_level, uint32_t raw_mode) {
    if (logical_level == 0u) return 0u;
    if (logical_level <= NUWA_BL_MIN_LEVEL) return NUWA_BL_MIN_LEVEL;
    if (logical_level >= NUWA_BL_MAX_LEVEL) return NUWA_BL_MAX_LEVEL;
    const uint32_t mode = nuwa_bl_curve_sanitize_mode(raw_mode);
    if (mode == NUWA_BL_CURVE_LINEAR) return logical_level;
    const uint32_t rel = logical_level - NUWA_BL_MIN_LEVEL;
    const uint32_t t_q16 = (uint32_t)(((uint64_t)rel * 65536ull + (NUWA_BL_SPAN / 2u)) / NUWA_BL_SPAN);
    const uint32_t y_q16 = nuwa_bl_curve_eval_q16(t_q16, mode);
    const uint32_t mapped = NUWA_BL_MIN_LEVEL + (uint32_t)(((uint64_t)y_q16 * NUWA_BL_SPAN + 32768ull) >> 16);
    if (mapped < NUWA_BL_MIN_LEVEL) return NUWA_BL_MIN_LEVEL;
    if (mapped > NUWA_BL_MAX_LEVEL) return NUWA_BL_MAX_LEVEL;
    return mapped;
}

#ifdef __cplusplus
}
#endif

#endif /* NUWA_BACKLIGHT_CURVE_H */
