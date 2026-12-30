// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host unit tests for SM8550 GPU DCVS policy (package/GpuDcvsPolicy.h).
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "../GpuDcvsPolicy.h"

namespace {
int gFails = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        ++gFails; \
    } \
} while (0)

ShengGpuDcvsInput baseInput(unsigned cur) {
    ShengGpuDcvsInput in = {};
    in.cur = cur;
    in.hold = 0;
    in.span_active = 1;
    in.active = true;
    in.busy_active = true;
    in.sum_busy = 1600000ull;   // 10% busy in 16 ms
    in.sum_ns = 16000000ull;
    in.need_mhz = 100ull;
    in.peak_mhz = 100ull;
    in.run_ns = 0;
    in.quiet_ns = 0;
    in.disp_age_ns = UINT64_MAX;
    in.touch_active = false;
    in.wake_active = false;
    in.gpu_mc = 65000;          // 65 C nominal
    return in;
}

void testConfigClamps() {
    auto c = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    CHECK(c.floor == 3 && c.active_floor == 6 && c.idle_ns == 400000000ull);
    CHECK(c.max_mc == 90000 && c.hyst_mc == 5000 && c.display_wake);

    auto cLow = sheng_gpu_dcvs_make_config(0, 1, 10, false, 40, 1);
    CHECK(cLow.floor == 1 && cLow.active_floor == 1 && cLow.idle_ns == 80000000ull);
    CHECK(cLow.max_mc == 70000 && cLow.hyst_mc == 2000 && !cLow.display_wake);

    auto cHigh = sheng_gpu_dcvs_make_config(99, 99, 99999, true, 200, 99);
    CHECK(cHigh.floor == SHENG_GPU_TOP && cHigh.active_floor == SHENG_GPU_TOP && cHigh.idle_ns == 5000000000ull);
    CHECK(cHigh.max_mc == 105000 && cHigh.hyst_mc == 5000);
}

void testImmediateTopAndStepRamp() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // 45% busy jumps immediately from L3 -> L8 (680 MHz)
    auto in = baseInput(3);
    in.sum_busy = 7200000ull; // 45%
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 1 && !d.display_boosted);

    // 25% busy steps +2 from L3 -> L5
    in = baseInput(3);
    in.sum_busy = 4000000ull; // 25%
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 5 && d.reason == 2);

    // 25% busy from L7 caps at L8
    in = baseInput(7);
    in.sum_busy = 4000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 2);
}

void testDisplayBoundBoostAndExpiry() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // Display fence wait 50 ms ago + active GPU at 10% busy -> instant L8 with display_boosted
    auto in = baseInput(3);
    in.disp_age_ns = 50000000ull;
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == SHENG_GPU_TOP && d.reason == 1 && d.display_boosted);

    // Expired display wait (251 ms) does NOT boost to L8; raises to active_floor L6 instead
    in = baseInput(3);
    in.disp_age_ns = 251000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6 && d.reason == 7 && !d.display_boosted);

    // Disabled display_wake ignores fresh display wait
    const auto cfgOff = sheng_gpu_dcvs_make_config(3, 6, 400, false, 90, 5);
    in = baseInput(3);
    in.disp_age_ns = 10000000ull;
    d = sheng_gpu_dcvs_decide(&cfgOff, &in, &st);
    CHECK(d.want == 6 && d.reason == 7 && !d.display_boosted);

    // Inactive GPU does NOT trigger display_bound even with fresh wait
    in = baseInput(3);
    in.active = false;
    in.busy_active = false;
    in.span_active = 0;
    in.sum_busy = 0;
    in.disp_age_ns = 5000000ull;
    in.quiet_ns = 100000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && !d.display_boosted && !d.rested);
}

void testActiveFloorAndAntiSawtoothHysteresis() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 90, 5);
    ShengGpuDcvsState st = {};

    // Starting at L8 with light active load (10% busy): requires 8 + hold windows to step down L8->L7
    auto in = baseInput(8);
    in.hold = 1; // just stepped up -> needs 9 windows
    for (unsigned i = 0; i < 8; ++i) {
        auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == 8);
    }
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 7 && d.reason == 3);

    // Once at active_floor L6 while busy_active, never steps down below L6
    st = {};
    in = baseInput(6);
    for (unsigned i = 0; i < 20; ++i) {
        d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == 6);
    }

    // Brief 350 ms CPU stall (idle GPU) does NOT drop to L3; >= 400 ms drops cleanly and sets rested
    st = {};
    in = baseInput(8);
    in.span_active = 0;
    in.active = false;
    in.busy_active = false;
    in.sum_busy = 0;
    in.quiet_ns = 350000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.rested);

    in.quiet_ns = 400000000ull;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.reason == 4 && d.rested);
}

void testThermalHeadroomAndCoolingHysteresis() {
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5); // 90..95 C band
    ShengGpuDcvsState st = {};
    auto in = baseInput(8);
    in.sum_busy = 14000000ull; // 87.5% busy -> wants L8

    // 88.8 C (steady-state gaming) and 90.0 C: full 680 MHz (L8), not warm_capped
    in.gpu_mc = 88800;
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !d.cooling_sample && !st.cooling);
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !d.cooling_sample && !st.cooling);

    // 90.6 C: rounded headroom keeps full 680 MHz (L8), no premature drop right above 90 C
    in.gpu_mc = 90600;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.warm_capped && !st.cooling);

    // Warm band eases across 4 steps down to warm_floor = L4 (401 MHz), avoiding steep mid-band drops
    const struct { int32_t mc; unsigned expect; } ladder[] = {
        {91000, 7}, {92000, 6}, {93200, 5}, {94600, 4},
    };
    for (const auto &pt : ladder) {
        in.gpu_mc = pt.mc;
        d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
        CHECK(d.want == pt.expect && d.warm_capped && !d.cooling_sample && !st.cooling);
    }
    // 95.0 C enters cooling latch -> floor L3
    in.gpu_mc = 95000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.cooling_sample && st.cooling);
    CHECK(!sheng_gpu_dcvs_eligible(&cfg, st.cooling, in.gpu_mc, 3));

    // Cooling latch holds at 91.0 C (above 90 C resume)
    in.gpu_mc = 91000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 3 && d.cooling_sample && st.cooling);

    // Exits cooling cleanly at <= 90.0 C -> back to L8
    in.gpu_mc = 90000;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !d.cooling_sample && !d.warm_capped && !st.cooling);

    // THERMAL_NONE clears cooling safely without UB
    st.cooling = true;
    in.gpu_mc = SHENG_GPU_THERMAL_NONE;
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8 && !st.cooling && !d.cooling_sample && !d.warm_capped);
    CHECK(sheng_gpu_dcvs_eligible(&cfg, st.cooling, SHENG_GPU_THERMAL_NONE, 3));
    CHECK(!sheng_gpu_dcvs_eligible(&cfg, st.cooling, SHENG_GPU_THERMAL_NONE, 8));

    // Runtime effective config (thermal_floor=1): warm band still floors at L4, hard cooldown drops to L1
    auto cfgLowFloor = cfg;
    cfgLowFloor.thermal_floor = 1;
    st = {};
    in.gpu_mc = 94600;
    d = sheng_gpu_dcvs_decide(&cfgLowFloor, &in, &st);
    CHECK(d.want == 4 && d.warm_capped && !d.cooling_sample && !st.cooling);
    in.gpu_mc = 95000;
    d = sheng_gpu_dcvs_decide(&cfgLowFloor, &in, &st);
    CHECK(d.want == 1 && d.cooling_sample && st.cooling);
}

void testBrightSaveDesktopFloor() {
    const auto base = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    auto cfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(cfg.floor == 3 && cfg.active_floor == 6 && cfg.allow_boost);
    sheng_gpu_dcvs_apply_bright_save(&cfg, SHENG_GPU_PM_AUTO, false, false, true);
    CHECK(cfg.floor == 1 && cfg.thermal_floor == 1 && cfg.active_floor == 6 && cfg.allow_boost);

    // Active GPU render (gaming) preserves floor=3 intact.
    auto gameCfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, true);
    sheng_gpu_dcvs_apply_bright_save(&gameCfg, SHENG_GPU_PM_AUTO, false, true, true);
    CHECK(gameCfg.floor == 3 && gameCfg.active_floor == 6);

    // bright_save=false keeps legacy floor=3.
    auto offCfg = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    sheng_gpu_dcvs_apply_bright_save(&offCfg, SHENG_GPU_PM_AUTO, false, false, false);
    CHECK(offCfg.floor == 3);
}
void testNuwaDefaultsAndPowerModes() {
    // Nuwa GpuPowerProbe defaults: gpu-dcvs-min=1, active-min=2, idle-ms=400, max-c=80, hyst-c=8,
    // display-wake OFF (opt-in), cpuss thermal cap OFF.
    const auto base = sheng_gpu_dcvs_make_config(1, 2, 400, false, 80, 8);
    CHECK(base.floor == 1 && base.active_floor == 2 && base.thermal_floor == 1);
    CHECK(base.idle_ns == 400000000ull && base.max_level == SHENG_GPU_TOP);
    CHECK(!base.display_wake && base.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_OFF);
    CHECK(!base.cpuss_thermal_cap && base.allow_boost);
    CHECK(base.max_mc == 80000 && base.hyst_mc == 8000);
    CHECK(sheng_gpu_mhz[1] == 220 && sheng_gpu_mhz[2] == 295 && sheng_gpu_mhz[SHENG_GPU_TOP] == 680);

    // Default AUTO on bright panel at nominal thermal: floor stays L1, active floor L2.
    auto eff = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(eff.floor == 1 && eff.active_floor == 2 && eff.max_level == SHENG_GPU_TOP);
    CHECK(eff.allow_boost && !eff.display_wake && eff.idle_ns == 400000000ull);

    // Low power clamps floor to L1, active_floor to <=L3, max_level to L5, disables boost.
    auto low = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_LOW_POWER, false, 0, false);
    CHECK(low.floor == 1 && low.active_floor == 2 && low.max_level == 5 && !low.allow_boost);

    // Panel off collapses to L1..L3, no boost, 80 ms idle poll.
    auto off = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, true, 0, false);
    CHECK(off.floor == 1 && off.active_floor == 1 && off.max_level == 3);
    CHECK(!off.allow_boost && !off.display_wake && off.idle_ns == 80000000ull);

    // Multi-source thermal pressure: Moderate/Heavy do not clamp GPU unless cpuss cap rollback is set.
    auto t1 = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 1, false);
    CHECK(t1.floor == 1 && t1.active_floor == 2 && t1.max_level == SHENG_GPU_TOP && !t1.display_wake);
    auto t2 = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 2, false);
    CHECK(t2.floor == 1 && t2.active_floor == 2 && t2.max_level == SHENG_GPU_TOP);
    auto capCfg = base;
    sheng_gpu_dcvs_set_cpuss_thermal_cap(&capCfg, true);
    auto t2cap = sheng_gpu_dcvs_effective_config_ex(&capCfg, SHENG_GPU_PM_AUTO, false, 2, false);
    CHECK(t2cap.floor == 1 && t2cap.active_floor == 2 && t2cap.max_level == 4 && !t2cap.allow_boost);
    auto t1cap = sheng_gpu_dcvs_effective_config_ex(&capCfg, SHENG_GPU_PM_AUTO, false, 1, false);
    CHECK(t1cap.max_level == 6);

    // Trapping -> max L2; Sleeping -> max L1; both disable boost.
    auto t3 = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 3, false);
    CHECK(t3.floor == 1 && t3.active_floor == 1 && t3.max_level == 2 && !t3.allow_boost);
    auto t4 = sheng_gpu_dcvs_effective_config_ex(&base, SHENG_GPU_PM_AUTO, false, 4, false);
    CHECK(t4.floor == 1 && t4.active_floor == 1 && t4.max_level == 1 && !t4.allow_boost);

    // Display wake mode opt-in: DESKTOP wakes on AUTO bright desktop through Moderate thermal pressure (board
    // #722: Moderate alone is routinely crossed by CPU-die heat during ordinary 120Hz UI scroll and must not
    // suppress the boost), suppressed while gaming or from Heavy pressure up.
    auto dispCfg = base;
    sheng_gpu_dcvs_set_display_wake_mode(&dispCfg, SHENG_GPU_DISPLAY_WAKE_DESKTOP);
    CHECK(dispCfg.display_wake);
    auto dDesk = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 0, false);
    CHECK(dDesk.display_wake);
    auto dGame = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 0, true);
    CHECK(!dGame.display_wake);
    auto dTherm1 = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 1, false);
    CHECK(dTherm1.display_wake);
    auto dTherm2 = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 2, false);
    CHECK(!dTherm2.display_wake);
    auto dLow = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_LOW_POWER, false, 0, false);
    CHECK(!dLow.display_wake);
    auto dPanel = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, true, 0, false);
    CHECK(!dPanel.display_wake);

    // ALWAYS mode stays on across power modes/panel/thermal unless panel/thermal overrides drop it;
    // out-of-range mode clamps to ALWAYS.
    sheng_gpu_dcvs_set_display_wake_mode(&dispCfg, 999u);
    CHECK(dispCfg.display_wake_mode == SHENG_GPU_DISPLAY_WAKE_ALWAYS && dispCfg.display_wake);
    auto dAlways = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 0, true);
    CHECK(dAlways.display_wake);
    auto dAlwaysPanel = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, true, 0, false);
    CHECK(!dAlwaysPanel.display_wake);
    auto dAlwaysTherm1 = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 1, false);
    CHECK(dAlwaysTherm1.display_wake);
    auto dAlwaysTherm2 = sheng_gpu_dcvs_effective_config_ex(&dispCfg, SHENG_GPU_PM_AUTO, false, 2, false);
    CHECK(!dAlwaysTherm2.display_wake);

    // Poll cadence: 16 ms active / 100 ms idle-at-floor (250 ms panel off), 16 ms when tracing.
    CHECK(sheng_gpu_dcvs_poll_ms(false, false, false) == 16u);
    CHECK(sheng_gpu_dcvs_poll_ms(false, true, false) == 100u);
    CHECK(sheng_gpu_dcvs_poll_ms(false, false, true) == 16u);
    CHECK(sheng_gpu_dcvs_poll_ms(true, false, false) == 100u);
    CHECK(sheng_gpu_dcvs_poll_ms(true, true, false) == 250u);
    CHECK(sheng_gpu_dcvs_poll_ms(true, true, true) == 250u);
}

void testSpanWindow50msAndAntiDilution() {
    constexpr uint64_t kMs = 1000000ull;

    // Slow-poll (100 ms >= 50 ms) idle windows followed by an 81.3 ms burst must NOT dilute across stale slots.
    ShengGpuDcvsSpan span = {};
    sheng_gpu_dcvs_span_init(&span, 3u);

    auto s0 = sheng_gpu_dcvs_span_record(&span, 0ull, 100ull * kMs, sheng_gpu_mhz[1], false);
    CHECK(s0.sum_ns == 100ull * kMs && s0.sum_busy == 0ull && s0.busy_pm == 0u && s0.need_mhz == 0ull && s0.span_active == 0u);
    auto s1 = sheng_gpu_dcvs_span_record(&span, 0ull, 100ull * kMs, sheng_gpu_mhz[1], false);
    CHECK(s1.sum_ns == 100ull * kMs && s1.sum_busy == 0ull && s1.span_active == 0u);

    const uint64_t burstNs = 81300000ull;
    auto s2 = sheng_gpu_dcvs_span_record(&span, burstNs, 100ull * kMs, sheng_gpu_mhz[1], true);
    CHECK(s2.sum_ns == 100ull * kMs && s2.sum_busy == burstNs && s2.busy_pm == 813u);
    CHECK(s2.need_mhz == 357ull && s2.span_active == 1u);

    // Transition from slow-poll (100 ms) to fast-poll (16 ms) evicts the stale 100 ms slot immediately.
    auto s3 = sheng_gpu_dcvs_span_record(&span, 14ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    CHECK(s3.sum_ns == 16ull * kMs && s3.sum_busy == 14ull * kMs && s3.busy_pm == 875u && s3.need_mhz == 701ull && s3.span_active == 1u);

    // Normal 3 x 16 ms (~48 ms) fast polling preserves full rolling accumulation.
    ShengGpuDcvsSpan fast = {};
    sheng_gpu_dcvs_span_init(&fast, 3u);
    auto f0 = sheng_gpu_dcvs_span_record(&fast, 8ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    CHECK(f0.sum_ns == 16ull * kMs && f0.sum_busy == 8ull * kMs && f0.busy_pm == 500u && f0.need_mhz == 401ull && f0.span_active == 0x1u);
    auto f1 = sheng_gpu_dcvs_span_record(&fast, 4ull * kMs, 16ull * kMs, sheng_gpu_mhz[4], true);
    CHECK(f1.sum_ns == 32ull * kMs && f1.sum_busy == 12ull * kMs && f1.busy_pm == 375u && f1.span_active == 0x3u);
    auto f2 = sheng_gpu_dcvs_span_record(&fast, 0ull, 16ull * kMs, sheng_gpu_mhz[4], false);
    CHECK(f2.sum_ns == 48ull * kMs && f2.sum_busy == 12ull * kMs && f2.busy_pm == 250u && f2.need_mhz == 200ull && f2.span_active == 0x6u);
    auto f3 = sheng_gpu_dcvs_span_record(&fast, 12ull * kMs, 16ull * kMs, sheng_gpu_mhz[6], true);
    CHECK(f3.sum_ns == 48ull * kMs && f3.sum_busy == 16ull * kMs && f3.busy_pm == 333u && f3.span_active == 0x5u);

    // Exact 50 ms boundary resets prior fast slots.
    auto f4 = sheng_gpu_dcvs_span_record(&fast, 25ull * kMs, SHENG_GPU_POLL_WINDOW_NS, sheng_gpu_mhz[6], true);
    CHECK(f4.sum_ns == SHENG_GPU_POLL_WINDOW_NS && f4.sum_busy == 25ull * kMs && f4.busy_pm == 500u && f4.need_mhz == 550ull && f4.span_active == 0x1u);

    // Clamping & reset invariants.
    ShengGpuDcvsSpan clamped = {};
    sheng_gpu_dcvs_span_init(&clamped, 0u);
    CHECK(clamped.span == 1u);
    sheng_gpu_dcvs_span_init(&clamped, 99u);
    CHECK(clamped.span == SHENG_GPU_SPAN_MAX);
    auto ov = sheng_gpu_dcvs_span_record(&clamped, 30ull * kMs, 16ull * kMs, sheng_gpu_mhz[1], true);
    CHECK(ov.sum_busy == 16ull * kMs && ov.busy_pm == 1000u);
    sheng_gpu_dcvs_span_reset(&clamped);
    CHECK(clamped.at == 0u && clamped.active_mask == 0u && clamped.ns[0] == 0ull);
}

void testDisplayWakeDefaultAndWarmCapHysteresis() {
    // Platform default display_wake mode: iOS=ALWAYS (2), macOS=DESKTOP (1).
    CHECK(sheng_gpu_dcvs_default_display_wake_mode(false) == SHENG_GPU_DISPLAY_WAKE_ALWAYS);
    CHECK(sheng_gpu_dcvs_default_display_wake_mode(true) == SHENG_GPU_DISPLAY_WAKE_DESKTOP);

    // Warm-cap 1 C hysteresis: once capped to L6 at 92.0 C, cooling 0.6 C to 91.4 C holds L6;
    // cooling > 1 C to 90.8 C relaxes to L7; cooling <= 90.0 C clears warm_cap completely.
    const auto cfg = sheng_gpu_dcvs_make_config(3, 6, 400, true, 95, 5);
    ShengGpuDcvsState st = {};
    auto in = baseInput(8);
    in.sum_busy = 14000000ull; // wants L8

    in.gpu_mc = 92000;
    auto d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6u && d.warm_capped && st.warm_cap == 6u);

    in.gpu_mc = 91400; // +1000 = 92400 -> h_limit=6 <= warm_cap(6), holds L6
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 6u && d.warm_capped && st.warm_cap == 6u);

    in.gpu_mc = 90800; // +1000 = 91800 -> h_limit=7 > warm_cap(6), relaxes to L7
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 7u && d.warm_capped && st.warm_cap == 7u);

    in.gpu_mc = 90000; // <= resume_mc clears warm_cap
    d = sheng_gpu_dcvs_decide(&cfg, &in, &st);
    CHECK(d.want == 8u && !d.warm_capped && st.warm_cap == 0u);
}
} // namespace

int main() {
    testConfigClamps();
    testImmediateTopAndStepRamp();
    testDisplayBoundBoostAndExpiry();
    testActiveFloorAndAntiSawtoothHysteresis();
    testThermalHeadroomAndCoolingHysteresis();
    testBrightSaveDesktopFloor();
    testNuwaDefaultsAndPowerModes();
    testSpanWindow50msAndAntiDilution();
    testDisplayWakeDefaultAndWarmCapHysteresis();
    if (gFails) {
        std::fprintf(stderr, "gpu_dcvs_policy_host: %d failures\n", gFails);
        return 1;
    }
    std::printf("PASS: gpu_dcvs_policy_host (all scenarios)\n");
    return 0;
}
