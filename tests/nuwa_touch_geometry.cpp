// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host-only geometry model for the nuwa touch/display chain:
//   ST FTM5 raw -> NuwaFtm5Core HID scaling -> NativeHidInput 0..32767 report
//   -> iOS logical canvas (fb-logical) -> GOP scanout (cover crop or full-frame).
// Build and run through tests/test_nuwa_touch_geometry.py. Nothing here touches
// IOKit, MDP registers, a device or target code; it only exercises the pure
// headers (NuwaFtm5Core.h, NuwaTapToWakeCore.h, NativeDpuGeometry.h) and the
// arithmetic the display/touch sources use.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "NuwaFtm5Core.h"
#include "NuwaTapToWakeCore.h"
#include "NativeDpuGeometry.h"

namespace {

unsigned checks;

#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(2); } \
    ++checks; \
} while (0)

constexpr uint32_t kPanelW = 1440u, kPanelH = 3200u;  // physical nuwa panel (PE video)

struct Canvas {
    uint32_t w, h;
    const char *name;
};

constexpr Canvas kD64{1284u, 2778u, "D64AP 22G100"};
constexpr Canvas kD93{1206u, 2622u, "D93AP 22G100"};

using native_dpu_geom::ScaleGeometry;

ScaleGeometry cover_geom(const Canvas &c) {
    return native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, true);
}

ScaleGeometry full_geom(const Canvas &c) {
    return native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, false);
}

uint32_t hid_scale(uint32_t raw, uint32_t rawMax, uint32_t hidMax, int flip) {
    const int v = nuwa_ftm5_scale(raw, rawMax, hidMax, flip);
    CHECK(v >= 0 && static_cast<uint32_t>(v) < hidMax);
    return static_cast<uint32_t>(v);
}

// NativeHidInput::transformCoordinate: HID axis value -> 16-bit 0..32767 report.
uint32_t hid_report(uint32_t value, uint32_t hidMax) {
    if (value >= hidMax) value = hidMax - 1u;
    return static_cast<uint32_t>((static_cast<uint64_t>(value) * 32767u) / (hidMax - 1u));
}

// Error numerator, in units of 1/kPanelW logical canvas pixels, between the
// canvas column the linear HID normalization reports at physical panel column p
// and the canvas column the scanout shows there:
//   touch:   p * canvasW / kPanelW
//   display: geom.srcX + p * geom.srcW / kPanelW  (cover and full-frame alike)
int64_t alignment_num(const Canvas &c, const ScaleGeometry &g, uint32_t p) {
    return static_cast<int64_t>(p) * (static_cast<int64_t>(c.w) - static_cast<int64_t>(g.srcW)) -
           static_cast<int64_t>(g.srcX) * static_cast<int64_t>(kPanelW);
}

// Same error if the touch side were remapped with a fixed crop (srcX, srcW):
// touch' = p * fixedW / kPanelW + fixedX.
int64_t fixed_crop_num(uint32_t fixedX, uint32_t fixedW, const ScaleGeometry &g, uint32_t p) {
    return static_cast<int64_t>(p) * (static_cast<int64_t>(fixedW) - static_cast<int64_t>(g.srcW)) +
           (static_cast<int64_t>(fixedX) - static_cast<int64_t>(g.srcX)) * static_cast<int64_t>(kPanelW);
}

int64_t max_abs_px(uint32_t fixedX, uint32_t fixedW, const ScaleGeometry &g) {
    const int64_t a = fixed_crop_num(fixedX, fixedW, g, 0u);
    const int64_t b = fixed_crop_num(fixedX, fixedW, g, kPanelW);
    const int64_t aa = a < 0 ? -a : a;
    const int64_t bb = b < 0 ? -b : b;
    const int64_t m = aa > bb ? aa : bb;
    CHECK(m % static_cast<int64_t>(kPanelW) == 0);
    return m / static_cast<int64_t>(kPanelW);
}

void test_ftm5_scaling() {
    // Panel geometry and HID axis maxima must stay the physical 1440x3200 panel
    // (never the logical canvas): super 14400x32000, standard 1440x3200.
    CHECK(NUWA_FTM5_STD_MAX_X == kPanelW && NUWA_FTM5_STD_MAX_Y == kPanelH);
    CHECK(NUWA_FTM5_SUPER_MAX_X == kPanelW * 10u && NUWA_FTM5_SUPER_MAX_Y == kPanelH * 10u);
    CHECK(NUWA_FTM5_HID_MAX_X == 30480u && NUWA_FTM5_HID_MAX_Y == 20320u);

    const uint32_t raws[] = {0u, 1u, 2u, 1439u, 1440u, 7199u, 7200u, 14398u, 14399u, 14400u, 20000u,
                             31999u, 32000u, 32001u, 65535u};
    for (int super = 0; super < 2; ++super) {
        const uint32_t rawMaxX = super ? NUWA_FTM5_SUPER_MAX_X : NUWA_FTM5_STD_MAX_X;
        const uint32_t rawMaxY = super ? NUWA_FTM5_SUPER_MAX_Y : NUWA_FTM5_STD_MAX_Y;
        for (int flip = 0; flip < 2; ++flip) {
            for (uint32_t raw : raws) {
                const uint32_t rx = raw < rawMaxX ? raw : rawMaxX - 1u;
                const uint32_t ry = raw < rawMaxY ? raw : rawMaxY - 1u;
                const uint32_t hx = hid_scale(raw, rawMaxX, NUWA_FTM5_HID_MAX_X, flip);
                const uint32_t hy = hid_scale(raw, rawMaxY, NUWA_FTM5_HID_MAX_Y, flip);
                // Linear over the whole physical axis: at most 1 HID unit of floor error.
                // Flipping mirrors about the axis maximum before the same scaling.
                const int64_t idealX = flip
                    ? static_cast<int64_t>(NUWA_FTM5_HID_MAX_X - 1u) -
                          static_cast<int64_t>(rx) * (NUWA_FTM5_HID_MAX_X - 1u) / (rawMaxX - 1u)
                    : static_cast<int64_t>(rx) * (NUWA_FTM5_HID_MAX_X - 1u) / (rawMaxX - 1u);
                const int64_t idealY = flip
                    ? static_cast<int64_t>(NUWA_FTM5_HID_MAX_Y - 1u) -
                          static_cast<int64_t>(ry) * (NUWA_FTM5_HID_MAX_Y - 1u) / (rawMaxY - 1u)
                    : static_cast<int64_t>(ry) * (NUWA_FTM5_HID_MAX_Y - 1u) / (rawMaxY - 1u);
                CHECK(static_cast<int64_t>(hx) - idealX >= -1 && static_cast<int64_t>(hx) - idealX <= 1);
                CHECK(static_cast<int64_t>(hy) - idealY >= -1 && static_cast<int64_t>(hy) - idealY <= 1);
                // Endpoints and clamping.
                if (!flip) {
                    CHECK(hid_scale(0u, rawMaxX, NUWA_FTM5_HID_MAX_X, 0) == 0u);
                    CHECK(hid_scale(rawMaxX - 1u, rawMaxX, NUWA_FTM5_HID_MAX_X, 0) == NUWA_FTM5_HID_MAX_X - 1u);
                    CHECK(hid_scale(rawMaxX, rawMaxX, NUWA_FTM5_HID_MAX_X, 0) == NUWA_FTM5_HID_MAX_X - 1u);
                } else {
                    CHECK(hid_scale(0u, rawMaxX, NUWA_FTM5_HID_MAX_X, 1) == NUWA_FTM5_HID_MAX_X - 1u);
                    CHECK(hid_scale(rawMaxX - 1u, rawMaxX, NUWA_FTM5_HID_MAX_X, 1) == 0u);
                    CHECK(hid_scale(rawMaxX, rawMaxX, NUWA_FTM5_HID_MAX_X, 1) == 0u);
                }
                // Report layer: 0..32767 over the same HID axis, composed error <= 3/32767.
                const uint32_t rep = hid_report(hx, NUWA_FTM5_HID_MAX_X);
                CHECK(rep <= 32767u);
                const int64_t idealRep = flip
                    ? 32767 - static_cast<int64_t>(rx) * 32767 / (rawMaxX - 1u)
                    : static_cast<int64_t>(rx) * 32767 / (rawMaxX - 1u);
                const int64_t diff = static_cast<int64_t>(rep) - idealRep;
                CHECK(diff >= -3 && diff <= 0);
                if (!flip && rx == 0u) CHECK(rep == 0u);
                if (!flip && rx == rawMaxX - 1u) CHECK(rep == 32767u);
            }
        }
    }
}

void test_ftm5_events() {
    struct nuwa_ftm5_state st;
    int needReset = 0;

    // Super-resolution event: slot 3, ttype 1, raw (12345, 23456) -> HID and panel px.
    nuwa_ftm5_init(&st, 1, 0, 0);
    uint8_t e[8] = {0x10u, 0x31u, 0u, 0u, 0u, 0u, 0u, 0u};
    const uint32_t rx = 12345u, ry = 23456u;
    e[2] = static_cast<uint8_t>(rx & 0xffu);
    e[3] = static_cast<uint8_t>((rx >> 8) & 0xffu);
    e[4] = static_cast<uint8_t>(ry & 0xffu);
    e[5] = static_cast<uint8_t>((ry >> 8) & 0xffu);
    CHECK(nuwa_ftm5_process_event(&st, e, &needReset) == 1);
    CHECK(needReset == 0);
    CHECK(st.active_mask == (1u << 3));
    CHECK(st.slot_x[3] == nuwa_ftm5_scale(rx, NUWA_FTM5_SUPER_MAX_X, NUWA_FTM5_HID_MAX_X, 0));
    CHECK(st.slot_y[3] == nuwa_ftm5_scale(ry, NUWA_FTM5_SUPER_MAX_Y, NUWA_FTM5_HID_MAX_Y, 0));
    CHECK(st.slot_raw_x[3] == static_cast<int>(rx / 10u));
    CHECK(st.slot_raw_y[3] == static_cast<int>(ry / 10u));
    CHECK(st.slot_raw_x[3] >= 0 && st.slot_raw_x[3] < static_cast<int>(kPanelW));
    CHECK(st.slot_raw_y[3] >= 0 && st.slot_raw_y[3] < static_cast<int>(kPanelH));

    // Standard-resolution event: slot 1, ttype 1, raw (1439, 3199) -> HID max-1.
    nuwa_ftm5_init(&st, 0, 0, 0);
    uint8_t s[8] = {0x10u, 0x11u, 0u, 0u, 0u, 0u, 0u, 0u};
    const uint32_t sx = 1439u, sy = 3199u;
    s[2] = static_cast<uint8_t>(sx & 0xffu);
    s[3] = static_cast<uint8_t>(((sx >> 8) & 0x0fu) | ((sy & 0x0fu) << 4));
    s[4] = static_cast<uint8_t>((sy >> 4) & 0xffu);
    CHECK(nuwa_ftm5_process_event(&st, s, &needReset) == 1);
    CHECK(st.active_mask == (1u << 1));
    CHECK(st.slot_x[1] == static_cast<int>(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(st.slot_y[1] == static_cast<int>(NUWA_FTM5_HID_MAX_Y - 1u));
    CHECK(st.slot_raw_x[1] == static_cast<int>(kPanelW - 1u));
    CHECK(st.slot_raw_y[1] == static_cast<int>(kPanelH - 1u));

    // Flips mirror both the HID value and the panel coordinate used by tap-to-wake.
    nuwa_ftm5_init(&st, 1, 1, 1);
    memset(e, 0, sizeof(e));
    e[0] = 0x10u; e[1] = 0x01u;
    e[2] = 0u; e[3] = 0u; e[4] = 0u; e[5] = 0u;
    CHECK(nuwa_ftm5_process_event(&st, e, &needReset) == 1);
    CHECK(st.slot_x[0] == static_cast<int>(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(st.slot_y[0] == static_cast<int>(NUWA_FTM5_HID_MAX_Y - 1u));
    CHECK(st.slot_raw_x[0] == static_cast<int>(kPanelW - 1u));
    CHECK(st.slot_raw_y[0] == static_cast<int>(kPanelH - 1u));

    // Out-of-range raw values clamp to the physical panel edge instead of wrapping.
    nuwa_ftm5_init(&st, 1, 0, 0);
    memset(e, 0, sizeof(e));
    e[0] = 0x10u; e[1] = 0x21u;  // slot 2
    const uint32_t ox = 30000u, oy = 60000u;
    e[2] = static_cast<uint8_t>(ox & 0xffu);
    e[3] = static_cast<uint8_t>((ox >> 8) & 0xffu);
    e[4] = static_cast<uint8_t>(oy & 0xffu);
    e[5] = static_cast<uint8_t>((oy >> 8) & 0xffu);
    CHECK(nuwa_ftm5_process_event(&st, e, &needReset) == 1);
    CHECK(st.slot_x[2] == static_cast<int>(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(st.slot_y[2] == static_cast<int>(NUWA_FTM5_HID_MAX_Y - 1u));
    CHECK(st.slot_raw_x[2] == static_cast<int>(kPanelW - 1u));
    CHECK(st.slot_raw_y[2] == static_cast<int>(kPanelH - 1u));

    // FOD-only release (0xb5) must not lift a normal contact; a real release does.
    uint8_t fod[8] = {0x30u, 0xb5u, 0u, 0u, 0u, 0u, 0u, 0u};
    CHECK(nuwa_ftm5_process_event(&st, fod, &needReset) == 0);
    CHECK(st.active_mask == (1u << 2));
    uint8_t up[8] = {0x30u, 0x20u, 0u, 0u, 0u, 0u, 0u, 0u};  // slot 2 up
    CHECK(nuwa_ftm5_process_event(&st, up, &needReset) == 1);
    CHECK(st.active_mask == 0u);
    // Controller reset event sets need_reset and clears contacts.
    uint8_t rst[8] = {0x03u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    CHECK(nuwa_ftm5_process_event(&st, e, &needReset) == 1);
    needReset = 0;
    CHECK(nuwa_ftm5_process_event(&st, rst, &needReset) == 1);
    CHECK(needReset == 1 && st.active_mask == 0u);
}

void test_x_dither() {
    // NuwaFtm5Touch.cpp publishContacts(): clamp to HID max, then +-1 HID unit
    // keep-alive toggle. It must stay in range and move the reported point by
    // less than 0.05 logical pixels on either canvas.
    CHECK(1206u * 20u < NUWA_FTM5_HID_MAX_X);  // 1 HID unit < 0.05 px on D93
    CHECK(1284u * 20u < NUWA_FTM5_HID_MAX_X);  // and on D64
    const int probes[] = {0, 1, 2, 15239, 15240, 30477, 30478, 30479, 30480, 40000};
    for (int raw : probes) {
        int x = raw;
        if (x >= static_cast<int>(NUWA_FTM5_HID_MAX_X)) x = static_cast<int>(NUWA_FTM5_HID_MAX_X) - 1;
        const int base = x;
        const int d0 = (base + 1 < static_cast<int>(NUWA_FTM5_HID_MAX_X)) ? (base + 1) : (base - 1);
        CHECK(d0 >= 0 && d0 < static_cast<int>(NUWA_FTM5_HID_MAX_X));
        const int delta = d0 - base;
        CHECK(delta == 1 || delta == -1);
        // Endpoint behaviour preserved: 0 -> 1, max-1 -> max-2.
        if (base == 0) CHECK(d0 == 1);
        if (base == static_cast<int>(NUWA_FTM5_HID_MAX_X) - 1) CHECK(d0 == base - 1);
    }
}

void test_ttw_panel_space() {
    // Tap-to-wake stays in physical panel coordinates and does not depend on the
    // logical canvas or the scanout crop.
    CHECK(NUWA_TTW_X_MAX == NUWA_FTM5_STD_MAX_X && NUWA_TTW_Y_MAX == NUWA_FTM5_STD_MAX_Y);
    CHECK(NUWA_TTW_X_MAX == kPanelW && NUWA_TTW_Y_MAX == kPanelH);
    CHECK(NUWA_TTW_EDGE_X == 50 && NUWA_TTW_EDGE_Y == 112);
    CHECK(nuwa_ttw_point_in_interior(NUWA_TTW_EDGE_X - 1, 500) == 0);
    CHECK(nuwa_ttw_point_in_interior(NUWA_TTW_EDGE_X, 500) == 1);
    CHECK(nuwa_ttw_point_in_interior(NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X, 500) == 1);
    CHECK(nuwa_ttw_point_in_interior(NUWA_TTW_X_MAX - NUWA_TTW_EDGE_X + 1, 500) == 0);
    CHECK(nuwa_ttw_point_in_interior(500, NUWA_TTW_EDGE_Y - 1) == 0);
    CHECK(nuwa_ttw_point_in_interior(500, NUWA_TTW_EDGE_Y) == 1);
    CHECK(nuwa_ttw_point_in_interior(500, NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y) == 1);
    CHECK(nuwa_ttw_point_in_interior(500, NUWA_TTW_Y_MAX - NUWA_TTW_EDGE_Y + 1) == 0);

    // The same raw panel coordinate is classified identically on both canvases:
    // the canvas size never enters nuwa_ttw_point_in_interior.
    for (uint32_t px : {0u, 40u, 49u, 50u, 720u, 1390u, 1391u, 1439u}) {
        const int a = nuwa_ttw_point_in_interior(static_cast<int32_t>(px), 1600);
        const int b = nuwa_ttw_point_in_interior(static_cast<int32_t>(px), 1600);
        CHECK(a == b);
        CHECK(a == (px >= 50u && px <= 1390u ? 1 : 0));
    }

    // Single tap followed by a second tap inside the double-tap window wakes.
    nuwa_ttw_state_t ttw;
    nuwa_ttw_init(&ttw, 2u);
    nuwa_ttw_on_display_power(&ttw, 0u, 1000000000ull, 0u);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 0, 1, 720, 1600, 2000000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 1, 1, 720, 1600, 2050000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 1, 0, 720, 1600, 2100000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 0, 1, 720, 1600, 2450000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 1, 1, 720, 1600, 2500000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&ttw, 1, 0, 720, 1600, 2550000000ull) == NUWA_TTW_WAKE);
    CHECK(ttw.wake_pulses == 1u);
    // A tap on the bezel margin is rejected (panel-space edge guard).
    nuwa_ttw_state_t edge;
    nuwa_ttw_init(&edge, 1u);
    nuwa_ttw_on_display_power(&edge, 0u, 1000000000ull, 0u);
    CHECK(nuwa_ttw_on_touch_xy(&edge, 0, 1, 20, 1600, 2000000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(nuwa_ttw_on_touch_xy(&edge, 1, 0, 20, 1600, 2100000000ull) == NUWA_TTW_SUPPRESS);
    CHECK(edge.wake_pulses == 0u);
}

void test_geometry() {
    // D93AP: 1206x2622 logical canvas -> 1180x2622 cover crop at x=13 on 1440x3200.
    const ScaleGeometry d93 = cover_geom(kD93);
    CHECK(native_dpu_geom::geometryValid(d93, kD93.w, kD93.h));
    CHECK(d93.srcX == 13u && d93.srcY == 0u && d93.srcW == 1180u && d93.srcH == 2622u);
    CHECK(d93.dstW == kPanelW && d93.dstH == kPanelH);
    CHECK(d93.pipeSrcX[0] == 13u && d93.pipeSrcW[0] == 590u);
#ifdef NATIVE_DPU_GEOMETRY_QSEED4_OVERFETCH
    CHECK(d93.pipeSrcX[1] == 602u && d93.pipeSrcW[1] == 591u);
    CHECK(d93.pipeFetchX[0] == 13u && d93.pipeFetchW[0] == 596u);
    CHECK(d93.pipeFetchX[1] == 597u && d93.pipeFetchW[1] == 596u);
    CHECK(native_dpu_geom::seamPhaseErrorX(d93) == 0u);
#elif defined(NATIVE_DPU_GEOMETRY_SEAM)
    CHECK(d93.pipeSrcX[1] == 603u && d93.pipeSrcW[1] == 590u);
    CHECK(d93.pipeFetchX[0] == 13u && d93.pipeFetchW[0] == 591u);
    CHECK(d93.pipeFetchX[1] == 603u && d93.pipeFetchW[1] == 591u);
    CHECK(native_dpu_geom::seamPhaseErrorX(d93) <= d93.dstW / 2u);
#else
    CHECK(d93.pipeSrcX[1] == 603u && d93.pipeSrcW[1] == 590u);
#endif
    // D64AP: 1284x2778 logical canvas -> 1250x2778 cover crop at x=17.
    const ScaleGeometry d64 = cover_geom(kD64);
    CHECK(native_dpu_geom::geometryValid(d64, kD64.w, kD64.h));
    CHECK(d64.srcX == 17u && d64.srcY == 0u && d64.srcW == 1250u && d64.srcH == 2778u);
    CHECK(d64.pipeSrcX[0] == 17u && d64.pipeSrcW[0] == 625u);
#ifdef NATIVE_DPU_GEOMETRY_QSEED4_OVERFETCH
    CHECK(d64.pipeSrcX[1] == 641u && d64.pipeSrcW[1] == 626u);
    CHECK(d64.pipeFetchX[0] == 17u && d64.pipeFetchW[0] == 631u);
    CHECK(d64.pipeFetchX[1] == 636u && d64.pipeFetchW[1] == 631u);
    CHECK(native_dpu_geom::seamPhaseErrorX(d64) == 0u);
#elif defined(NATIVE_DPU_GEOMETRY_SEAM)
    CHECK(d64.pipeSrcX[1] == 642u && d64.pipeSrcW[1] == 625u);
    CHECK(d64.pipeFetchX[0] == 17u && d64.pipeFetchW[0] == 626u);
    CHECK(d64.pipeFetchX[1] == 642u && d64.pipeFetchW[1] == 626u);
    CHECK(native_dpu_geom::seamPhaseErrorX(d64) <= d64.dstW / 2u);
#else
    CHECK(d64.pipeSrcX[1] == 642u && d64.pipeSrcW[1] == 625u);
#endif
    // Cover crop keeps the aspect ratio within 200 ppm on both canvases.
    auto cross_ok = [](const ScaleGeometry &g) {
        const int64_t diff = static_cast<int64_t>(kPanelW) * g.srcH - static_cast<int64_t>(kPanelH) * g.srcW;
        const int64_t ad = diff < 0 ? -diff : diff;
        return ad * 1000000 < static_cast<int64_t>(kPanelH) * g.srcW * 200;
    };
    CHECK(cross_ok(d93));
    CHECK(cross_ok(d64));

    // dpu-aspect=0 / full-frame blit: full canvas, no crop.
    const ScaleGeometry f93 = full_geom(kD93);
    CHECK(native_dpu_geom::geometryValid(f93, kD93.w, kD93.h));
    CHECK(f93.srcX == 0u && f93.srcY == 0u && f93.srcW == 1206u && f93.srcH == 2622u);
    const ScaleGeometry f64 = full_geom(kD64);
    CHECK(native_dpu_geom::geometryValid(f64, kD64.w, kD64.h));
    CHECK(f64.srcX == 0u && f64.srcY == 0u && f64.srcW == 1284u && f64.srcH == 2778u);

    // Exact panel aspect and exact panel canvas crop nothing.
    const ScaleGeometry even = native_dpu_geom::computeScaleGeometry(1242u, 2760u, kPanelW, kPanelH, true);
    CHECK(even.srcX == 0u && even.srcY == 0u && even.srcW == 1242u && even.srcH == 2760u);
    const ScaleGeometry panel = native_dpu_geom::computeScaleGeometry(kPanelW, kPanelH, kPanelW, kPanelH, true);
    CHECK(panel.srcX == 0u && panel.srcW == kPanelW && panel.srcH == kPanelH);

    // Both canvases are narrower than the panel's height budget: no vertical crop,
    // so the vertical touch axis stays aligned in every branch.
    CHECK(d93.srcY == 0u && d93.srcH == kD93.h);
    CHECK(d64.srcY == 0u && d64.srcH == kD64.h);
}

void test_alignment() {
    const ScaleGeometry d93c = cover_geom(kD93), d93f = full_geom(kD93);
    const ScaleGeometry d64c = cover_geom(kD64), d64f = full_geom(kD64);
    const uint32_t cols[] = {0u, 1u, 13u, 17u, 360u, 603u, 720u, 1000u, 1439u, 1440u};

    // Full-frame (dstFull -> full srcRect stretched to 1440x3200): the linear HID
    // normalization (physical panel fraction -> logical canvas) is exactly aligned.
    for (uint32_t p : cols) {
        CHECK(alignment_num(kD93, d93f, p) == 0);
        CHECK(alignment_num(kD64, d64f, p) == 0);
    }

    // Cover crop: visual content is p*srcW/panelW + srcX, touch reports
    // p*canvasW/panelW. The error is linear in p, zero at the centre, and
    // +-srcX canvas pixels at the left/right edges.
    CHECK(alignment_num(kD93, d93c, 0u) == -static_cast<int64_t>(d93c.srcX) * kPanelW);
    CHECK(alignment_num(kD93, d93c, kPanelW / 2u) == 0);
    CHECK(alignment_num(kD93, d93c, kPanelW) == static_cast<int64_t>(d93c.srcX) * kPanelW);
    CHECK(alignment_num(kD64, d64c, 0u) == -static_cast<int64_t>(d64c.srcX) * kPanelW);
    CHECK(alignment_num(kD64, d64c, kPanelW / 2u) == 0);
    CHECK(alignment_num(kD64, d64c, kPanelW) == static_cast<int64_t>(d64c.srcX) * kPanelW);
    CHECK(d93c.srcX == 13u && d64c.srcX == 17u);
    // Middle columns agree: (canvasW - srcW) * p == srcX * panelW at p = panelW/2.
    CHECK(static_cast<int64_t>(kD93.w - d93c.srcW) * (kPanelW / 2u) ==
          static_cast<int64_t>(d93c.srcX) * kPanelW);
    CHECK(static_cast<int64_t>(kD64.w - d64c.srcW) * (kPanelW / 2u) ==
          static_cast<int64_t>(d64c.srcX) * kPanelW);
}

void test_unconditional_crop_rejected() {
    // Differential: a fixed crop remap on the touch side (touch' = p*W/1440 + X)
    // can only fix the one branch whose geometry it matches; it breaks every
    // other branch. This is why the FTM5/HID path must not hardcode a D93 crop.
    const ScaleGeometry d93c = cover_geom(kD93), d93f = full_geom(kD93);
    const ScaleGeometry d64c = cover_geom(kD64), d64f = full_geom(kD64);

    // D93 cover constants (x=13, w=1180): fixes D93 cover only.
    CHECK(max_abs_px(13u, 1180u, d93c) == 0);
    CHECK(max_abs_px(13u, 1180u, d93f) == 13);  // breaks aligned D93 full-frame
    CHECK(max_abs_px(13u, 1180u, d64c) == 74);  // destroys D64 cover
    CHECK(max_abs_px(13u, 1180u, d64f) == 91);  // destroys D64 full-frame

    // Old D64 cover constants (x=17, w=1250): fixes D64 cover only.
    CHECK(max_abs_px(17u, 1250u, d64c) == 0);
    CHECK(max_abs_px(17u, 1250u, d64f) == 17);
    CHECK(max_abs_px(17u, 1250u, d93c) == 74);
    CHECK(max_abs_px(17u, 1250u, d93f) == 61);

    // Identity (no touch remap) is the only constant that is correct on both
    // full-frame branches and wrong only on cover.
    CHECK(max_abs_px(0u, 1206u, d93f) == 0);
    CHECK(max_abs_px(0u, 1206u, d93c) == 13);
    CHECK(max_abs_px(0u, 1284u, d64f) == 0);
    CHECK(max_abs_px(0u, 1284u, d64c) == 17);
}

enum class Branch { None, Cover, FullFrame };

struct Scanout {
    bool directOn;         // dpu-scanout>=2, primary, UFS DPU map/state ready
    bool dpuScaleArg;      // dpu-scale != 0 (default 1)
    bool aspectArg;        // dpu-aspect != 0 (default 1)
    bool videoPanelOk;     // PE_current_console: 1440x3200 depth 32 stride sane
    bool rotated;          // video.v_rotate != 0
    bool topologyOk;       // boot loader left two half-width VIG pipes + mixers
    bool surfaceStrideOk;  // stride >= w*4, <= 0xffff, 4-byte aligned
    bool dstFull;          // dstRect == [0,0,canvasW,canvasH]
    bool srcOrigin;        // srcRect[0]==0 && srcRect[1]==0
    bool half;             // half-float surface
    bool gpuBypass;
    bool latchPending;     // latchRequest != nullptr (previous direct flip not yet latched)
    bool bootFlushPending; // returning to the boot buffer, flush not yet latched
    bool transferred;      // kickOnce sees a retired-pending swap (transferred == true)
    bool gopDirectPipeline;// gopDirectPipeline boot arg
    bool stagedRequestPending; // stagedRequest != nullptr
};

// Hand-written mirror of NativeLegacyDisplay.cpp startDirect()/handleTransfer()/
// kickOnce() branch conditions. It does not execute target code or registers.
// Note: kickOnce() short-circuits before the transfer body while a latch is
// pending (:2054-2062), so handleTransfer's own `!latchRequest` guard is not
// reachable from that path; a pending latch stages or defers the next swap
// (see latch_stage_choice) instead of presenting anything through directToBoot().
Branch select_branch(const Canvas &c, const Scanout &in, ScaleGeometry *geom) {
    const ScaleGeometry cover = native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, in.aspectArg);
    const ScaleGeometry full = native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, false);
    if (!in.videoPanelOk || in.rotated) return Branch::None;  // transfer rejects v_rotate
    if (in.bootFlushPending) return Branch::None;             // kickOnce stat(2): boot flush pending
    if (in.latchPending) return Branch::None;                 // kickOnce stages or defers; no scanout now
    const bool dpuScale = in.directOn && in.dpuScaleArg && in.topologyOk;
    const bool directFault = in.directOn && in.dpuScaleArg && !in.topologyOk;
    const bool nativeFull = (c.w == kPanelW && c.h == kPanelH);
    const bool scaledOk = dpuScale && !nativeFull && in.dstFull && in.srcOrigin && in.surfaceStrideOk &&
                          c.h <= kPanelH && native_dpu_geom::geometryValid(cover, c.w, c.h);
    if (scaledOk && !directFault && !in.half && !in.gpuBypass) {
        *geom = cover;
        return Branch::Cover;
    }
    if (in.dstFull && in.srcOrigin) {
        *geom = full;
        return Branch::FullFrame;
    }
    return Branch::None;
}

enum class LatchStage { None, Deferred, StagedCover };

// kickOnce() while latchRequest != nullptr:
//   if(transferred) { if(gopDirectPipeline && directOn && latchRequest && !stagedRequest)
//                         { tryStageNext(); return; } stat(2); return; }
//   if(latchRequest) { stat(2); return; }
// tryStageNext() stages only the scaled direct path (srcW/srcH != panel and
// scaledSurface); flipStagedNow() later flips it with the geometry chosen at
// stage time (flipScaled when stagedScaled). Every other pending-latch case is
// deferred with stat(2). Nothing is presented on the boot-buffer full-frame path.
LatchStage latch_stage_choice(const Canvas &c, const Scanout &in, ScaleGeometry *geom) {
    if (!in.latchPending) return LatchStage::None;
    const ScaleGeometry cover = native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, in.aspectArg);
    const bool dpuScale = in.directOn && in.dpuScaleArg && in.topologyOk;
    const bool directFault = in.directOn && in.dpuScaleArg && !in.topologyOk;
    const bool nativeFull = (c.w == kPanelW && c.h == kPanelH);
    const bool scaledOk = dpuScale && !nativeFull && in.dstFull && in.srcOrigin && in.surfaceStrideOk &&
                          c.h <= kPanelH && native_dpu_geom::geometryValid(cover, c.w, c.h);
    if (in.transferred && in.gopDirectPipeline && in.directOn && !directFault && !in.bootFlushPending &&
        !in.stagedRequestPending && !in.gpuBypass && !in.half && scaledOk) {
        *geom = cover;
        return LatchStage::StagedCover;
    }
    return LatchStage::Deferred;
}

void test_branches() {
    ScaleGeometry g{};
    const Scanout base{true, true, true, true, false, true, true, true, true, false, false,
                       false, false, true, true, false};

    // Defaults (board.toml: dpu-scanout=2, no dpu-scale/dpu-aspect override) and
    // the stock two-pipe topology: cover crop.
    CHECK(select_branch(kD93, base, &g) == Branch::Cover);
    CHECK(g.srcX == 13u && g.srcW == 1180u && g.srcH == 2622u);
    CHECK(select_branch(kD64, base, &g) == Branch::Cover);
    CHECK(g.srcX == 17u && g.srcW == 1250u && g.srcH == 2778u);

    // dpu-scale=0: GPU/CPU full-frame blit -> aligned linear touch.
    Scanout s = base;
    s.dpuScaleArg = false;
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && g.srcW == 1206u);
    CHECK(alignment_num(kD93, g, 0u) == 0 && alignment_num(kD93, g, kPanelW) == 0);
    CHECK(select_branch(kD64, s, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && g.srcW == 1284u);

    // Topology rejected (directFault): stays on the full-frame fallback.
    s = base;
    s.topologyOk = false;
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && alignment_num(kD93, g, kPanelW) == 0);

    // Direct scanout off (dpu-scanout<2): full-frame fallback.
    s = base;
    s.directOn = false;
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);

    // Rotated console: no cover, and the legacy transfer refuses v_rotate.
    s = base;
    s.rotated = true;
    CHECK(select_branch(kD93, s, &g) == Branch::None);
    CHECK(select_branch(kD64, s, &g) == Branch::None);

    // dpu-aspect=0: scaler stays on but geometry is full-canvas (no crop) -> aligned.
    s = base;
    s.aspectArg = false;
    CHECK(select_branch(kD93, s, &g) == Branch::Cover);
    CHECK(g.srcX == 0u && g.srcW == 1206u && g.srcH == 2622u);
    CHECK(alignment_num(kD93, g, 0u) == 0 && alignment_num(kD93, g, kPanelW) == 0);
    CHECK(select_branch(kD64, s, &g) == Branch::Cover);
    CHECK(g.srcX == 0u && g.srcW == 1284u);

    // Unusable stride (narrower than the canvas, >0xffff, unaligned) rejects the
    // scaler branch and falls back to the full-frame path.
    s = base;
    s.surfaceStrideOk = false;
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);
    CHECK(alignment_num(kD93, g, 0u) == 0);

    // dstRect not the full canvas or srcRect not at the origin: not this path.
    s = base;
    s.dstFull = false;
    CHECK(select_branch(kD93, s, &g) == Branch::None);
    s = base;
    s.srcOrigin = false;
    CHECK(select_branch(kD93, s, &g) == Branch::None);

    // Exact physical canvas (1440x3200): identity scanout in either mode.
    const Canvas panel{1440u, 3200u, "1440x3200"};
    CHECK(select_branch(panel, base, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && g.srcW == 1440u && alignment_num(panel, g, 720u) == 0);
}

void test_latch_and_rotation_contrast() {
    ScaleGeometry g{};
    const Scanout base{true, true, true, true, false, true, true, true, true, false, false,
                       false, false, true, true, false};

    // latchRequest transient: kickOnce() short-circuits before the transfer body
    // (:2056 tryStageNext / :2062 stat(2)), so select_branch presents nothing and
    // a pending latch never reaches directToBoot()/the full-frame copy. The direct
    // branch's !latchRequest guard is not reachable from this path.
    Scanout s = base;
    s.latchPending = true;
    CHECK(select_branch(kD93, s, &g) == Branch::None);
    CHECK(select_branch(kD64, s, &g) == Branch::None);
    // With the direct pipeline active the next frame is staged (tryStageNext) and
    // flipStagedNow() later flips it with the geometry chosen at stage time.
    CHECK(latch_stage_choice(kD93, s, &g) == LatchStage::StagedCover);
    CHECK(g.srcX == 13u && g.srcW == 1180u && g.srcH == 2622u);
    CHECK(alignment_num(kD93, g, 0u) == -static_cast<int64_t>(g.srcX) * kPanelW);
    g = ScaleGeometry{};
    CHECK(latch_stage_choice(kD64, s, &g) == LatchStage::StagedCover);
    CHECK(g.srcX == 17u && g.srcW == 1250u);
    // Already staged / pipeline off / swapped-not-transferred: kickOnce returns
    // stat(2), no scanout and no staging.
    s = base;
    s.latchPending = true;
    s.stagedRequestPending = true;
    g = ScaleGeometry{};
    CHECK(select_branch(kD93, s, &g) == Branch::None);
    CHECK(latch_stage_choice(kD93, s, &g) == LatchStage::Deferred);
    s = base;
    s.latchPending = true;
    s.gopDirectPipeline = false;
    CHECK(latch_stage_choice(kD93, s, &g) == LatchStage::Deferred);
    s = base;
    s.latchPending = true;
    s.transferred = false;  // kickOnce: if(latchRequest){stat(2);return;}
    CHECK(latch_stage_choice(kD93, s, &g) == LatchStage::Deferred);
    // tryStageNext() rejects a non-scaled surface, so nothing is staged.
    s = base;
    s.latchPending = true;
    s.dpuScaleArg = false;
    CHECK(latch_stage_choice(kD93, s, &g) == LatchStage::Deferred);
    // A deferred/staged frame is not presented on the boot-buffer full-frame path.
    CHECK(select_branch(kD93, s, &g) == Branch::None);

    // Boot flush pending: kickOnce returns stat(2), no scanout in this call.
    s = base;
    s.bootFlushPending = true;
    CHECK(select_branch(kD93, s, &g) == Branch::None);

    // Rotation rejected: video.v_rotate != 0 makes handleTransfer return NotReady
    // and keeps startDirect's dpuScale unarmed. Non-rotated fallbacks still scan.
    s = base;
    s.rotated = true;
    CHECK(select_branch(kD93, s, &g) == Branch::None);
    CHECK(select_branch(kD64, s, &g) == Branch::None);
    s = base;
    s.rotated = false;
    s.topologyOk = false;  // non-rotated fallback after a rejected scaler topology
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && alignment_num(kD93, g, 0u) == 0 && alignment_num(kD93, g, kPanelW) == 0);
    s = base;
    s.dpuScaleArg = false;  // non-rotated fallback with the scaler switched off
    CHECK(select_branch(kD93, s, &g) == Branch::FullFrame);
    CHECK(g.srcX == 0u && alignment_num(kD93, g, kPanelW) == 0);
    // Non-rotated, scaler on, stock two-pipe topology: the only cover branch.
    s = base;
    CHECK(select_branch(kD93, s, &g) == Branch::Cover);
    CHECK(g.srcX == 13u && alignment_num(kD93, g, 0u) == -13 * static_cast<int64_t>(kPanelW));
}

void test_scaled_surface_gate() {
    // Mirrors NativeLegacyDisplay::scaledSurface() plus geometryValid().
    auto ok = [](const Canvas &c, uint64_t stride, bool dpuScale, bool aspect) {
        if (!dpuScale || c.w < 2u || !c.h || c.h > kPanelH) return false;
        if (stride < static_cast<uint64_t>(c.w) * 4u || stride > 0xffffu || (stride & 3u)) return false;
        return native_dpu_geom::geometryValid(
            native_dpu_geom::computeScaleGeometry(c.w, c.h, kPanelW, kPanelH, aspect), c.w, c.h);
    };
    CHECK(ok(kD93, 1206ull * 4u, true, true));
    CHECK(ok(kD93, 4832u, true, true));
    CHECK(ok(kD93, 4864u, true, true));
    CHECK(!ok(kD93, 1206ull * 4u - 4u, true, true));  // narrower than the canvas
    CHECK(!ok(kD93, 65536u, true, true));             // stride > 0xffff
    CHECK(!ok(kD93, 1206ull * 4u + 2u, true, true));  // not 4-byte aligned
    CHECK(!ok(kD93, 1206ull * 4u, false, true));      // dpu-scale=0
    CHECK(ok(kD93, 1206ull * 4u, true, false));       // dpu-aspect=0 geometry still valid
    CHECK(ok(kD64, 1284ull * 4u, true, true));
}

}  // namespace

int main() {
    test_ftm5_scaling();
    test_ftm5_events();
    test_x_dither();
    test_ttw_panel_space();
    test_geometry();
    test_alignment();
    test_unconditional_crop_rejected();
    test_branches();
    test_latch_and_rotation_contrast();
    test_scaled_surface_gate();
    std::printf("MODEL: hand-written mirror of NativeLegacyDisplay.cpp branch conditions; no target code executed\n");
    std::printf("PASS: nuwa_touch_geometry_host (%u checks)\n", checks);
    return 0;
}
