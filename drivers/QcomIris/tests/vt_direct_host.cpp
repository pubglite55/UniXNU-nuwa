// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the VideoToolbox host's direct CAPTURE layout checks (kernel/VtDirect.h). Built by tools/check.sh.
#include <stdio.h>
#include <stdlib.h>
#include "VtDirect.h"

#define CHECK(x) do { if (!(x)) { printf("vt_direct: FAILED %s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static vtdirect::Surface surface(uint32_t format, uint64_t base, uint64_t size, uint64_t off0, uint64_t off1, uint64_t bpr0,
                                 uint64_t bpr1, uint32_t planes = 2) {
    vtdirect::Surface v;
    v.base = base; v.size = size; v.id = 1; v.format = format; v.planes = planes;
    v.plane[0] = {350, 224, off0, bpr0};
    v.plane[1] = {350, 112, off1, bpr1};
    return v;
}

int main(void) {
    /* 22G100 AVC 384x224 NV12: luma 4096..90112, chroma 90112..133120, surface 133616 (496 bytes of slack), device length 131072. */
    const uint32_t v420 = vtdirect::Format420v;
    CHECK(vtdirect::planeBytes(384, 224) == 129024);
    CHECK(vtdirect::planeBytes(384, 224) == 384u * 224 + 384u * 112);
    CHECK(vtdirect::pageBytes(129024) == 131072);
    const vtdirect::Surface avc = surface(v420, 0x1005DA000ull, 133616, 4096, 90112, 384, 384);
    CHECK(vtdirect::surfaceFits(avc, false, 384, 224, 131072));
    /* The surface has room for the plane data (133120 <= 133616) even though not for the rounded device length (4096+131072). */
    CHECK(vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133120, 4096, 90112, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133119, 4096, 90112, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(avc, false, 384, 224, 131073));   /* device length past the page-rounded mapping */
    CHECK(!vtdirect::surfaceFits(avc, false, 384, 224, 129023));   /* device length shorter than the plane data */
    CHECK(vtdirect::surfaceFits(avc, false, 384, 224, 129024));
    /* A later page-aligned plane offset with enough room. */
    CHECK(vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 8192 + 129024, 8192, 8192 + 86016, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 8192 + 129023, 8192, 8192 + 86016, 384, 384), false, 384, 224, 131072));
    /* Layout mismatches: row stride, chroma offset, format, plane count, alignment, height alignment. */
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133616, 4096, 90112, 320, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133616, 4096, 90112, 384, 320), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133616, 4096, 90116, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(avc, true, 384, 224, 131072));    /* P010 flag with 420v */
    CHECK(!vtdirect::surfaceFits(surface(vtdirect::FormatX420, 0x1005DA000ull, 133616, 4096, 90112, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133616, 4096, 90112, 384, 384, 1), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA001ull, 133616, 4096, 90112, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(surface(v420, 0x1005DA000ull, 133616, 4097, 90113, 384, 384), false, 384, 224, 131072));
    CHECK(!vtdirect::surfaceFits(avc, false, 384, 226, 131072));   /* height not a multiple of 32 */
    CHECK(!vtdirect::surfaceFits(avc, false, 0, 224, 131072));
    CHECK(!vtdirect::surfaceFits(avc, false, 384, 0, 131072));
    /* A P010 10-bit surface (xf20) with the device's 4352 stride and enough room fits. */
    const uint64_t p010Luma = 4352ull * 2304, p010Data = vtdirect::planeBytes(4352, 2304);
    CHECK(p010Data == 15040512);
    CHECK(vtdirect::surfaceFits(surface(vtdirect::FormatXf20, 0x104C00000ull, 4096 + p010Data, 4096, 4096 + p010Luma, 4352, 4352),
                                true, 4352, 2304, 15040512));
    /* The observed HEVC 2176x2304 P010 surface: bpr 4224 (not 4352) and 14608240 bytes (no room): stays !fit. */
    CHECK(!vtdirect::surfaceFits(surface(vtdirect::FormatX420, 0x104C00000ull, 14608240, 4096, 9736192, 4224, 4224),
                                 true, 4352, 2304, 15040512));
    CHECK(!vtdirect::surfaceFits(surface(vtdirect::FormatX420, 0x104C00000ull, 14608240, 4096, 9736192, 4352, 4352),
                                 true, 4352, 2304, 15040512));
    printf("vt_direct: direct CAPTURE layout (AVC 384x224 4096/90112 133616 fits; boundaries, layout mismatches, HEVC 4224/4352 !fit): ok\n");
    return 0;
}
