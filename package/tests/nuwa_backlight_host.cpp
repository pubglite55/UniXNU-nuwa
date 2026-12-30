// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host tests for the linear slider/nits mapping shared with package/AppleARMBacklight.cpp.
#include <cstdint>
#include <cstdio>
#include "NuwaBacklightMath.h"
#include "NuwaBacklightCurve.h"

static int checks = 0;
static int failures = 0;

static void check(bool cond, const char *what, int a = 0, int b = 0) {
    ++checks;
    if (!cond) {
        ++failures;
        std::printf("FAIL: %s (a=%d b=%d)\n", what, a, b);
    }
}

int main() {
    // Endpoints and linear midpoint: 0..65535 maps uniformly onto DBV 4..2047 (2..500 nits).
    check(levelForSlider(0) == kPanelMinLevel, "slider 0 -> min DBV", (int)levelForSlider(0));
    check(levelForSlider(65535) == kPanelMaxLevel, "slider max -> max DBV", (int)levelForSlider(65535));
    check(levelForSlider(65536) == kPanelMaxLevel, "slider clamp high", (int)levelForSlider(65536));
    check(levelForSlider(32768) == 1026, "slider midpoint -> 1026", (int)levelForSlider(32768));
    check(levelForSlider(16384) == 515, "slider quarter -> 515", (int)levelForSlider(16384));
    check(levelForSlider(49152) == 1536, "slider three-quarter -> 1536", (int)levelForSlider(49152));

    // The former cubic curve (8t + 62t^2 + 30t^3)/100 gave ~33.5 nits at t=0.25 and ~268 nits at
    // t=0.75. Linear mapping must land near 126.5 and 375.4 nits respectively.
    check(panelMilliNits(levelForSlider(16384)) == 126561u, "quarter slider nits", (int)panelMilliNits(levelForSlider(16384)));
    check(panelMilliNits(levelForSlider(32768)) == 251122u, "mid slider nits", (int)panelMilliNits(levelForSlider(32768)));
    check(panelMilliNits(levelForSlider(49152)) == 375439u, "three-quarter slider nits", (int)panelMilliNits(levelForSlider(49152)));
    check(panelMilliNits(levelForSlider(16384)) > 120000u, "not cubic at 0.25");
    check(panelMilliNits(levelForSlider(16384)) < 132000u, "linear at 0.25 upper");

    // Uniform steps for equal slider increments (step 257 of 65535 -> ~8.01 DBV per step).
    for (uint32_t p = 0; p + 257u <= 65535u; p += 257u) {
        const uint32_t a = levelForSlider(p), b = levelForSlider(p + 257u);
        check(b >= a, "slider monotonic", (int)p);
        check(b - a >= 7u && b - a <= 10u, "slider uniform step", (int)p, (int)(b - a));
    }

    // curveLevel is the same linear scale for normalized 0..65536.
    check(curveLevel(0) == kPanelMinLevel, "curve 0", (int)curveLevel(0));
    check(curveLevel(32768) == 1026, "curve mid", (int)curveLevel(32768));
    check(curveLevel(65536) == kPanelMaxLevel, "curve max", (int)curveLevel(65536));
    check(curveLevel(65537) == kPanelMaxLevel, "curve clamp", (int)curveLevel(65537));
    check(midCurveNitsFixed() == panelNitsFixed(curveLevel(32768)), "mid derived from curve");
    check(midCurveNitsFixed() == 16457524u, "mid fixed nits", (int)midCurveNitsFixed());
    check(midCurveNits() == 251u, "mid marketing nits", (int)midCurveNits());

    // Published milliNits/nits clamp at [2, 500] and every level round-trips through 16.16 nits.
    check(panelMilliNits(0) == 2000u && panelMilliNits(4) == 2000u, "milli min clamp");
    check(panelMilliNits(2047) == 500000u && panelMilliNits(0xffffu) == 500000u, "milli max clamp");
    for (uint32_t level = kPanelMinLevel; level <= kPanelMaxLevel; ++level) {
        check(panelLevelForNits(panelNitsFixed(level)) == level, "nits roundtrip", (int)level);
        check(levelFromNits(true, panelNitsFixed(level)) == level, "levelFromNits panel roundtrip", (int)level);
        if (level > kPanelMinLevel)
            check(panelMilliNits(level) >= panelMilliNits(level - 1u), "milli monotonic", (int)level);
    }
    check(levelFromNits(true, 0) == 0, "panel zero nits keeps off path");
    check(levelFromNits(true, 1) == kPanelMinLevel, "panel small nits clamps min");
    check(levelFromNits(true, -1) == 0, "panel negative nits keeps off path");
    check(levelFromNits(true, (int32_t)((kMinNits - 1u) << 16)) == kPanelMinLevel, "panel below min clamp");
    check(levelFromNits(true, (int32_t)((kMaxNits + 1u) << 16)) == kPanelMaxLevel, "panel above max clamp");

    // Actual published nits follow linear slider fraction 2 + 498*t within half a DBV step (125 mNits).
    double maxErrorMilli = 0.0;
    for (uint32_t p = 0; p <= 65535u; ++p) {
        const double t = (double)p / 65535.0;
        const double expected = 2000.0 + 498000.0 * t;
        const double actual = (double)panelMilliNits(levelForSlider(p));
        const double err = actual > expected ? actual - expected : expected - actual;
        if (err > maxErrorMilli) maxErrorMilli = err;
    }
    check(maxErrorMilli <= 125.0, "slider->nits linear within half DBV", (int)maxErrorMilli);

    // KTZ8866 non-gPanel path stays unchanged (proportional 0..kMaxNits).
    check(maxLevel(true) == kPanelMaxLevel && maxLevel(false) == kMaxLevel, "maxLevel");
    check(levelFromNits(false, 0) == 0, "ktz 0 nits");
    check(levelFromNits(false, 1 << 16) == 4, "ktz 1 nit", (int)levelFromNits(false, 1 << 16));
    check(levelFromNits(false, 2 << 16) == 8, "ktz 2 nits", (int)levelFromNits(false, 2 << 16));
    check(levelFromNits(false, 250 << 16) == 1024, "ktz 250 nits", (int)levelFromNits(false, 250 << 16));
    check(levelFromNits(false, 500 << 16) == kMaxLevel, "ktz 500 nits", (int)levelFromNits(false, 500 << 16));
    check(levelFromNits(false, 1000 << 16) == kMaxLevel, "ktz clamp high");

    // --- EM-cycle debounce (em16ShadowAfterSend/em16DebouncedTarget) ---
    // Shadow tracking mirrors NuwaPanelCore.h's wantsEm16Pulse() hysteresis exactly.
    check(em16ShadowAfterSend(-1, 400) == 0, "em16 shadow unknown above threshold -> 3-pulse");
    check(em16ShadowAfterSend(-1, 300) == 1, "em16 shadow unknown below threshold -> 16-pulse");
    check(em16ShadowAfterSend(-1, kEm16PeakRefreshDbvThreshold) == 1, "em16 shadow unknown at threshold -> 16-pulse");
    check(em16ShadowAfterSend(0, kEm16PulseEnterDbv) == 1, "em16 shadow 3-pulse enters at <=325");
    check(em16ShadowAfterSend(0, kEm16HoldAboveEnter) == 0, "em16 shadow 3-pulse stays above 325 (outside deadband)");
    check(em16ShadowAfterSend(1, kEm16PulseExitDbv) == 0, "em16 shadow 16-pulse exits at >=336");
    check(em16ShadowAfterSend(1, kEm16PulseExitDbv - 1u) == 1, "em16 shadow 16-pulse stays below 336");
    check(em16ShadowAfterSend(0, 0) == 0, "em16 shadow untouched when target is 0 (sleep)");
    check(em16ShadowAfterSend(1, 0) == 1, "em16 shadow untouched when target is 0 (sleep), 16-pulse side");
    // sanitizeDbv's deadband (326..328->325, 329..331->332) must be mirrored, not bypassed.
    check(em16ShadowAfterSend(0, 327u) == 1, "em16 shadow deadband 327 snaps to 325 -> enters 16-pulse");
    check(em16ShadowAfterSend(1, 330u) == 1, "em16 shadow deadband 330 snaps to 332 but stays < 336");

    // Debounce: shadow unknown (-1) or target 0 always pass through unchanged, regardless of dwell.
    check(em16DebouncedTarget(325u, -1, 1000, 5000) == 325u, "em16 debounce bypass when shadow unknown");
    check(em16DebouncedTarget(0u, 0, 1000, 5000) == 0u, "em16 debounce bypass for target 0");
    // Outside the dwell window (now >= dwellUntil), every target passes through unchanged.
    check(em16DebouncedTarget(325u, 0, 5000, 5000) == 325u, "em16 debounce passthrough at dwell boundary");
    check(em16DebouncedTarget(336u, 1, 9999, 5000) == 336u, "em16 debounce passthrough after dwell expires");
    // Inside the dwell window, a target that would flip the shadow is held on the current side.
    check(em16DebouncedTarget(325u, 0, 1000, 5000) == kEm16HoldAboveEnter, "em16 debounce holds 3-pulse side");
    check(em16DebouncedTarget(320u, 0, 1000, 5000) == kEm16HoldAboveEnter, "em16 debounce holds 3-pulse side (lower)");
    check(em16DebouncedTarget(327u, 0, 1000, 5000) == kEm16HoldAboveEnter, "em16 debounce holds 3-pulse side (deadband)");
    check(em16DebouncedTarget(336u, 1, 1000, 5000) == kEm16HoldBelowExit, "em16 debounce holds 16-pulse side");
    check(em16DebouncedTarget(400u, 1, 1000, 5000) == kEm16HoldBelowExit, "em16 debounce holds 16-pulse side (higher)");
    // Inside the dwell window, a target that stays on the already-settled side passes through unchanged.
    check(em16DebouncedTarget(400u, 0, 1000, 5000) == 400u, "em16 debounce no-op staying 3-pulse side");
    check(em16DebouncedTarget(300u, 1, 1000, 5000) == 300u, "em16 debounce no-op staying 16-pulse side");
    // The held values must themselves be stable: re-applying sanitizeDbv's deadband must not undo them.
    check(em16MirrorSanitizeDbv(kEm16HoldAboveEnter) == kEm16HoldAboveEnter, "em16 hold-above survives sanitizeDbv mirror");
    check(em16MirrorSanitizeDbv(kEm16HoldBelowExit) == kEm16HoldBelowExit, "em16 hold-below survives sanitizeDbv mirror");
    check(kEm16HoldAboveEnter > kEm16PulseEnterDbv, "em16 hold-above stays out of 16-pulse side");
    check(kEm16HoldBelowExit < kEm16PulseExitDbv, "em16 hold-below stays out of 3-pulse side");

    // Simulated noisy ALS flapping across the band for 3 seconds (1 update per 16 ms, alternating
    // 320/340) must not re-send more than one real flip per kEm16MinDwellMs: drive the same state
    // machine AppleARMBacklight.cpp::setLevel() does and count how many real flips occur.
    {
        int shadow = -1;
        uint64_t dwellUntil = 0;
        int flips = 0;
        const int totalSteps = 3000 / 16;  // ~3 s at a 16 ms fade step
        for (int i = 0; i < totalSteps; ++i) {
            const uint32_t raw = (i % 2 == 0) ? 320u : 340u;  // noisy ALS alternating across the band
            const uint64_t nowAbs = (uint64_t)i * 16u;
            const uint32_t sent = em16DebouncedTarget(raw, shadow, nowAbs, dwellUntil);
            const int next = em16ShadowAfterSend(shadow, sent);
            if (shadow >= 0 && next != shadow) {
                ++flips;
                dwellUntil = nowAbs + kEm16MinDwellMs;
            }
            shadow = next;
        }
        // Without debouncing, alternating 320/340 every 16 ms would flip on every single step
        // (totalSteps - 1, since the first observation only sets the shadow). With a 2 s dwell over
        // a 3 s window, at most 2 real flips can occur (one to start, one after the dwell elapses).
        check(flips <= 2, "em16 debounce caps flips under noisy ALS", flips);
        check(totalSteps - 1 > 50, "em16 debounce test actually simulates many raw crossings", totalSteps - 1);
    }

    // --- Perceptual brightness curve (NuwaBacklightCurve.h) ---
    check(nuwa_bl_curve_sanitize_mode(0u) == NUWA_BL_CURVE_LINEAR, "curve sanitize 0");
    check(nuwa_bl_curve_sanitize_mode(1u) == NUWA_BL_CURVE_GAMMA_20, "curve sanitize 1");
    check(nuwa_bl_curve_sanitize_mode(2u) == NUWA_BL_CURVE_GAMMA_22, "curve sanitize 2");
    check(nuwa_bl_curve_sanitize_mode(3u) == NUWA_BL_CURVE_GAMMA_24, "curve sanitize 3");
    check(nuwa_bl_curve_sanitize_mode(99u) == NUWA_BL_CURVE_DEFAULT, "curve sanitize oob -> default");
    check(nuwa_bl_curve_mid_nits(NUWA_BL_CURVE_LINEAR) == NUWA_BL_LEGACY_MID_NITS, "curve linear mid nits");
    check(nuwa_bl_curve_mid_nits(NUWA_BL_CURVE_GAMMA_22) == NUWA_BL_LINEAR_MID_NITS, "curve gamma22 linear mid nits");
    for (uint32_t mode = 0u; mode <= NUWA_BL_CURVE_GAMMA_24; ++mode) {
        check(nuwa_bl_curve_map(0u, mode) == 0u, "curve 0 stays 0", (int)mode);
        check(nuwa_bl_curve_map(1u, mode) == NUWA_BL_MIN_LEVEL, "curve below min clamps", (int)mode);
        check(nuwa_bl_curve_map(NUWA_BL_MIN_LEVEL, mode) == NUWA_BL_MIN_LEVEL, "curve min endpoint", (int)mode);
        check(nuwa_bl_curve_map(NUWA_BL_MAX_LEVEL, mode) == NUWA_BL_MAX_LEVEL, "curve max endpoint", (int)mode);
        check(nuwa_bl_curve_map(4096u, mode) == NUWA_BL_MAX_LEVEL, "curve above max clamps", (int)mode);
        uint32_t prev = 0u;
        for (uint32_t lvl = NUWA_BL_MIN_LEVEL; lvl <= NUWA_BL_MAX_LEVEL; ++lvl) {
            const uint32_t cur = nuwa_bl_curve_map(lvl, mode);
            check(cur >= prev, "curve monotonic", (int)mode, (int)lvl);
            if (mode == NUWA_BL_CURVE_LINEAR) check(cur == lvl, "linear identity", (int)lvl);
            prev = cur;
        }
    }
    // Mid-slider perceptual gamma 2.2 gives finer dark control (~22% physical DBV at 50% slider).
    const uint32_t g20Mid = nuwa_bl_curve_map(1026u, NUWA_BL_CURVE_GAMMA_20);
    const uint32_t g22Mid = nuwa_bl_curve_map(1026u, NUWA_BL_CURVE_GAMMA_22);
    const uint32_t g24Mid = nuwa_bl_curve_map(1026u, NUWA_BL_CURVE_GAMMA_24);
    check(g24Mid < g22Mid && g22Mid < g20Mid && g20Mid < 1026u, "gamma ordering at midpoint", (int)g22Mid, (int)g20Mid);
    check(g22Mid >= 430u && g22Mid <= 470u, "gamma 2.2 midpoint ~449 DBV", (int)g22Mid);

    if (failures) {
        std::printf("FAIL: nuwa backlight host: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("PASS: nuwa backlight host: %d checks (linear slider->DBV/nits, mid=251 nits, round-trips, KTZ unchanged, EM-cycle debounce)\n", checks);
    return 0;
}
