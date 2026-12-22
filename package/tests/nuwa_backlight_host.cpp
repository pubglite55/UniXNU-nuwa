// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for the linear slider/nits mapping shared with package/AppleARMBacklight.cpp.
#include <cstdint>
#include <cstdio>
#include "NuwaBacklightMath.h"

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

    if (failures) {
        std::printf("FAIL: nuwa backlight host: %d/%d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("PASS: nuwa backlight host: %d checks (linear slider->DBV/nits, mid=251 nits, round-trips, KTZ unchanged)\n", checks);
    return 0;
}
