/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* C11 host check that NuwaFtm5Core.h and NuwaTapToWakeCore.h stay plain C and
 * keep the physical panel axis maxima. Built by tests/test_nuwa_touch_geometry.py. */
#include <stdio.h>
#include "NuwaFtm5Core.h"
#include "NuwaTapToWakeCore.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 2; } } while (0)

int main(void) {
    CHECK(NUWA_FTM5_STD_MAX_X == 1440u && NUWA_FTM5_STD_MAX_Y == 3200u);
    CHECK(NUWA_FTM5_SUPER_MAX_X == 14400u && NUWA_FTM5_SUPER_MAX_Y == 32000u);
    CHECK(NUWA_FTM5_HID_MAX_X == 30480u && NUWA_FTM5_HID_MAX_Y == 20320u);
    CHECK(NUWA_TTW_X_MAX == 1440 && NUWA_TTW_Y_MAX == 3200);
    CHECK(nuwa_ftm5_scale(0u, NUWA_FTM5_SUPER_MAX_X, NUWA_FTM5_HID_MAX_X, 0) == 0);
    CHECK(nuwa_ftm5_scale(NUWA_FTM5_SUPER_MAX_X - 1u, NUWA_FTM5_SUPER_MAX_X, NUWA_FTM5_HID_MAX_X, 0) ==
          (int)(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(nuwa_ftm5_scale(NUWA_FTM5_SUPER_MAX_Y - 1u, NUWA_FTM5_SUPER_MAX_Y, NUWA_FTM5_HID_MAX_Y, 0) ==
          (int)(NUWA_FTM5_HID_MAX_Y - 1u));
    CHECK(nuwa_ftm5_scale(0u, NUWA_FTM5_SUPER_MAX_X, NUWA_FTM5_HID_MAX_X, 1) ==
          (int)(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(nuwa_ftm5_scale(NUWA_FTM5_STD_MAX_X - 1u, NUWA_FTM5_STD_MAX_X, NUWA_FTM5_HID_MAX_X, 0) ==
          (int)(NUWA_FTM5_HID_MAX_X - 1u));
    CHECK(nuwa_ttw_point_in_interior(50, 112) == 1);
    CHECK(nuwa_ttw_point_in_interior(49, 112) == 0);
    CHECK(nuwa_ttw_point_in_interior(1390, 3088) == 1);
    CHECK(nuwa_ttw_point_in_interior(1391, 3088) == 0);
    printf("PASS: nuwa_touch_core_c\n");
    return 0;
}
