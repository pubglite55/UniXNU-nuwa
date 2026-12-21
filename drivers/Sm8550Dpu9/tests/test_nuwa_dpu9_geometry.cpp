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

    std::printf("PASS: nuwa_dpu9_geometry_host (%u checks)\n", checks);
    return 0;
}
