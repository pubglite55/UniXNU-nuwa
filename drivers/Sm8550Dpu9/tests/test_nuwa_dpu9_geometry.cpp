// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for NativeDpuGeometry.h (SM8550 DPU 9.0 two-pipe aspect fit / odd-width split).
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "NativeDpuGeometry.h"

using native_dpu_geom::ScaleGeometry;

static unsigned checks;
#define CHECK(x) do { \
    if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } \
    ++checks; \
} while (0)

static uint64_t absdiff(uint64_t a, uint64_t b) { return a > b ? a - b : b - a; }

int main() {
    // 22G100 logical canvas 1284x2778 on physical 1440x3200 panel: aspect ratio 0.4622 vs 0.4500.
    // Cover-crop removes the +2.71% anisotropic stretch while keeping a full-panel image.
    const ScaleGeometry nuwa = native_dpu_geom::computeScaleGeometry(1284u, 2778u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(nuwa, 1284u, 2778u));
    CHECK(nuwa.dstW == 1440u && nuwa.dstH == 3200u);
    CHECK(nuwa.srcY == 0u && nuwa.srcH == 2778u);
    CHECK(nuwa.srcW == 1250u && nuwa.srcX == 17u);
    CHECK(nuwa.pipeSrcX[0] == 17u && nuwa.pipeSrcW[0] == 625u);
    CHECK(nuwa.pipeSrcX[1] == 642u && nuwa.pipeSrcW[1] == 625u);
    const uint64_t crossDiff = absdiff(uint64_t(1440u) * nuwa.srcH, uint64_t(3200u) * nuwa.srcW);
    const uint64_t crossBase = uint64_t(3200u) * nuwa.srcW;
    const uint64_t oldCrossDiff = absdiff(uint64_t(1440u) * 2778u, uint64_t(3200u) * 1284u);
    CHECK(crossDiff * 1000000u < crossBase * 200u);      // < 200 ppm anisotropic error (actual ~80 ppm)
    CHECK(oldCrossDiff * 1000000u > crossBase * 20000u); // old full-canvas stretch was ~2.6%

    // D93AP: 1206x2622 becomes a 1180x2622 crop. Verify both edges and the mixer seam.
    const ScaleGeometry pro = native_dpu_geom::computeScaleGeometry(1206u, 2622u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(pro, 1206u, 2622u));
    CHECK(pro.srcX == 13u && pro.srcY == 0u && pro.srcW == 1180u && pro.srcH == 2622u);
    CHECK(pro.pipeSrcX[0] == 13u && pro.pipeSrcW[0] == 590u);
    CHECK(pro.pipeSrcX[1] == 603u && pro.pipeSrcW[1] == 590u);
#ifdef NATIVE_DPU_GEOMETRY_SEAM
    CHECK(pro.pipeFetchX[0] == 13u && pro.pipeFetchW[0] == 591u);
    CHECK(pro.pipeFetchX[1] == 603u && pro.pipeFetchW[1] == 591u);
    CHECK(native_dpu_geom::seamPhaseErrorX(pro) <= pro.dstW / 2u);
#endif

    // 1242x2760 has the exact 0.45 panel aspect: no crop, equal pipe widths, uniform scale.
    const ScaleGeometry even = native_dpu_geom::computeScaleGeometry(1242u, 2760u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(even, 1242u, 2760u));
    CHECK(even.srcX == 0u && even.srcY == 0u && even.srcW == 1242u && even.srcH == 2760u);
    CHECK(even.pipeSrcX[0] == 0u && even.pipeSrcW[0] == 621u);
    CHECK(even.pipeSrcX[1] == 621u && even.pipeSrcW[1] == 621u);
    CHECK(uint64_t(1440u) * 2760u == uint64_t(3200u) * 1242u);

    // Exact physical panel canvas: identity geometry.
    const ScaleGeometry panel = native_dpu_geom::computeScaleGeometry(1440u, 3200u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(panel, 1440u, 3200u));
    CHECK(panel.srcX == 0u && panel.srcY == 0u && panel.srcW == 1440u && panel.srcH == 3200u);
    CHECK(panel.pipeSrcW[0] == 720u && panel.pipeSrcW[1] == 720u);

    // Odd canvas width: the two pipes must cover the exact source span, never dropping the right column.
    const ScaleGeometry oddFit = native_dpu_geom::computeScaleGeometry(1285u, 2778u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(oddFit, 1285u, 2778u));
    CHECK(oddFit.srcX == 17u && oddFit.srcW == 1250u);
    CHECK((1285u - oddFit.srcW) - oddFit.srcX == 18u); // symmetric rounding for odd canvas
    const ScaleGeometry oddRaw = native_dpu_geom::computeScaleGeometry(1285u, 2778u, 1440u, 3200u, false);
    CHECK(native_dpu_geom::geometryValid(oddRaw, 1285u, 2778u));
    CHECK(oddRaw.srcW == 1285u && oddRaw.pipeSrcW[0] == 642u && oddRaw.pipeSrcW[1] == 643u);
    CHECK(oddRaw.pipeSrcX[0] == 0u && oddRaw.pipeSrcX[1] == 642u);
    CHECK(oddRaw.pipeSrcW[0] + oddRaw.pipeSrcW[1] == oddRaw.srcW);

    // Taller-than-panel canvas: crop height symmetrically and keep full width.
    const ScaleGeometry tall = native_dpu_geom::computeScaleGeometry(1284u, 3000u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(tall, 1284u, 3000u));
    CHECK(tall.srcX == 0u && tall.srcW == 1284u);
    CHECK(tall.srcH == 2853u && tall.srcY == 73u);
    CHECK(tall.pipeSrcW[0] == 642u && tall.pipeSrcW[1] == 642u);

    // dpu-aspect=0 keeps legacy full-canvas geometry (still with exact odd-width split).
    const ScaleGeometry legacy = native_dpu_geom::computeScaleGeometry(1284u, 2778u, 1440u, 3200u, false);
    CHECK(native_dpu_geom::geometryValid(legacy, 1284u, 2778u));
    CHECK(legacy.srcX == 0u && legacy.srcY == 0u && legacy.srcW == 1284u && legacy.srcH == 2778u);

    // Invalid canvas dimensions produce an invalid geometry for callers/testing.
    const ScaleGeometry bad = native_dpu_geom::computeScaleGeometry(0u, 2778u, 1440u, 3200u, true);
    CHECK(!native_dpu_geom::geometryValid(bad, 0u, 2778u));

#ifdef NATIVE_DPU_GEOMETRY_SEAM
    // 0019: one scanout-wide phase recurrence and bounded adjacent source columns.
    // Nuwa #25 log canvas 1125x2436 covers to 1096x2436 (sx=14, even split 548/548).
    const ScaleGeometry nuwa1125 = native_dpu_geom::computeScaleGeometry(1125u, 2436u, 1440u, 3200u, true);
    CHECK(native_dpu_geom::geometryValid(nuwa1125, 1125u, 2436u));
    CHECK(nuwa1125.srcX == 14u && nuwa1125.srcW == 1096u && nuwa1125.srcH == 2436u);
    CHECK(nuwa1125.pipeSrcX[0] == 14u && nuwa1125.pipeSrcW[0] == 548u);
    CHECK(nuwa1125.pipeSrcX[1] == 562u && nuwa1125.pipeSrcW[1] == 548u);
    CHECK(nuwa1125.pipeFetchX[0] == 14u && nuwa1125.pipeFetchW[0] == 549u);
    CHECK(nuwa1125.pipeFetchX[1] == 562u && nuwa1125.pipeFetchW[1] == 549u);
    CHECK(nuwa1125.phaseStepX == uint32_t((1096ull << 21) / 1440u));
    CHECK(nuwa1125.phaseStepY == uint32_t((2436ull << 21) / 3200u));
    CHECK(nuwa1125.phaseInitX[0] == 0u && nuwa1125.phaseInitX[1] == 0u);
    CHECK(nuwa1125.phaseInitY[0] == 0u && nuwa1125.phaseInitY[1] == 0u);
    CHECK(native_dpu_geom::seamPhaseErrorX(nuwa1125) <= nuwa1125.dstW / 2u);
    CHECK(nuwa1125.pipeFetchX[0] + nuwa1125.pipeFetchW[0] <= 1125u);
    CHECK(nuwa1125.pipeFetchX[1] + nuwa1125.pipeFetchW[1] <= 1125u);

    // Same #25 canvas with dpu-aspect=0: odd 1125 split 562/563 must phase-initialise
    // the right VIG by 0.5 source pixel instead of restarting at zero.
    const ScaleGeometry raw1125 = native_dpu_geom::computeScaleGeometry(1125u, 2436u, 1440u, 3200u, false);
    CHECK(native_dpu_geom::geometryValid(raw1125, 1125u, 2436u));
    CHECK(raw1125.pipeSrcW[0] == 562u && raw1125.pipeSrcW[1] == 563u);
    CHECK(raw1125.pipeFetchX[0] == 0u && raw1125.pipeFetchW[0] == 563u);
    CHECK(raw1125.pipeFetchX[1] == 562u && raw1125.pipeFetchW[1] == 563u);
    CHECK(raw1125.phaseStepX == uint32_t((1125ull << 21) / 1440u));
    CHECK(raw1125.phaseStepX == 1638400u);
    CHECK(raw1125.phaseInitX[1] == (1u << 20)); // exact 0.5 px in Q21
    CHECK(native_dpu_geom::seamPhaseErrorX(raw1125) == 0u);
    CHECK(native_dpu_geom::phasePositionX(raw1125, 0u, raw1125.dstW / 2u - 1u) + raw1125.phaseStepX ==
          native_dpu_geom::phasePositionX(raw1125, 1u, 0u));

    // 1284x2778 cover crop and raw canvas, 1242x2760 exact aspect, and native 1440x3200.
    CHECK(nuwa.phaseStepX == uint32_t((1250ull << 21) / 1440u));
    CHECK(nuwa.phaseStepY == uint32_t((2778ull << 21) / 3200u));
    CHECK(nuwa.pipeFetchX[0] == 17u && nuwa.pipeFetchW[0] == 626u);
    CHECK(nuwa.pipeFetchX[1] == 642u && nuwa.pipeFetchW[1] == 626u);
    CHECK(native_dpu_geom::seamPhaseErrorX(nuwa) <= nuwa.dstW / 2u);
    CHECK(legacy.phaseStepX == uint32_t((1284ull << 21) / 1440u));
    CHECK(legacy.pipeFetchW[0] == 643u && legacy.pipeFetchW[1] == 642u);
    CHECK(legacy.phaseInitX[1] == 0u);
    CHECK(native_dpu_geom::seamPhaseErrorX(legacy) <= legacy.dstW / 2u);
    CHECK(even.phaseStepX == uint32_t((1242ull << 21) / 1440u));
    CHECK(even.phaseStepY == uint32_t((2760ull << 21) / 3200u));
    CHECK(even.pipeFetchW[0] == 622u && even.pipeFetchW[1] == 621u);
    CHECK(even.phaseInitX[1] == 0u);
    CHECK(native_dpu_geom::seamPhaseErrorX(even) <= even.dstW / 2u);
    CHECK(panel.phaseStepX == (1u << 21) && panel.phaseStepY == (1u << 21));
    CHECK(panel.pipeFetchW[0] == 721u && panel.pipeFetchW[1] == 720u);
    CHECK(panel.phaseInitX[1] == 0u && native_dpu_geom::seamPhaseErrorX(panel) == 0u);
    CHECK(oddRaw.phaseStepX == uint32_t((1285ull << 21) / 1440u));
    CHECK(oddRaw.phaseInitX[1] > 0u && oddRaw.phaseInitX[1] < native_dpu_geom::kPhaseUnit);
    CHECK(oddRaw.pipeFetchW[0] == 643u && oddRaw.pipeFetchW[1] == 643u);
    CHECK(native_dpu_geom::seamPhaseErrorX(oddRaw) <= oddRaw.dstW / 2u);
    CHECK(tall.phaseStepY == uint32_t((2853ull << 21) / 3200u));
    CHECK(tall.pipeFetchW[0] == 643u && tall.pipeFetchW[1] == 642u);

    // Out-of-bounds / unsupported geometry stays invalid so callers keep the existing fallback.
    const ScaleGeometry huge = native_dpu_geom::computeScaleGeometry(16385u, 100u, 1440u, 3200u, true);
    CHECK(!native_dpu_geom::geometryValid(huge, 16385u, 100u));
    const ScaleGeometry oddPanel = native_dpu_geom::computeScaleGeometry(1284u, 2778u, 1439u, 3200u, true);
    CHECK(!native_dpu_geom::geometryValid(oddPanel, 1284u, 2778u));
    const ScaleGeometry tooFar = native_dpu_geom::computeScaleGeometry(2u, 2u, 1440u, 3200u, false);
    CHECK(!native_dpu_geom::geometryValid(tooFar, 2u, 2u));
    const ScaleGeometry hugeStep = native_dpu_geom::computeScaleGeometry(16384u, 16384u, 2u, 2u, false);
    CHECK(!native_dpu_geom::geometryValid(hugeStep, 16384u, 16384u));
    ScaleGeometry badFetch = raw1125;
    badFetch.pipeFetchW[0] += 2u;
    CHECK(!native_dpu_geom::geometryValid(badFetch, 1125u, 2436u));
    badFetch = raw1125;
    badFetch.pipeFetchX[1] = 1124u;
    badFetch.pipeFetchW[1] = 563u;
    CHECK(!native_dpu_geom::geometryValid(badFetch, 1125u, 2436u));
    badFetch = raw1125;
    badFetch.phaseInitX[1] = native_dpu_geom::kPhaseUnit;
    CHECK(!native_dpu_geom::geometryValid(badFetch, 1125u, 2436u));
    badFetch = raw1125;
    badFetch.phaseStepX = 0u;
    CHECK(!native_dpu_geom::geometryValid(badFetch, 1125u, 2436u));
#endif

    std::printf("PASS: nuwa_dpu9_geometry_host (%u checks)\n", checks);
    return 0;
}
