/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host tests of NuwaRtcOffsetCore.h: record layout, CRC, plausible bounds, PMIC counter reset
 * rejection, save threshold and the boot plan that never moves the calendar backward.
 * cc -std=c11 -Wall -Wextra -Werror -I.. nuwa_rtc_offset_host.c -o nuwa_rtc_offset_host */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../NuwaRtcOffsetCore.h"

enum {
    RAW = 8147u,
    RAW_ADVANCED = 8147u + 3600u
};

/* 2026-12-17 03:37:00 +08:00 = 1797449820 UTC, the calibration point recorded by the
 * hardware probe; raw 8147 is an arbitrary small PMK8550 counter value. */
static const int64_t WALL = 1797449820LL;
static const int64_t OFFSET = WALL - (int64_t)RAW;

static void test_record_roundtrip(void) {
    uint8_t rec[NUWA_RTC_RECORD_BYTES];
    assert(nuwa_rtc_encode_record(rec, RAW, OFFSET));
    assert(memcmp(rec, NUWA_RTC_OFFSET_MAGIC, 8u) == 0);
    assert(nuwa_rtc_get_le32(rec + 8u) == NUWA_RTC_OFFSET_VERSION);
    assert(nuwa_rtc_get_le32(rec + 12u) == RAW);
    assert(nuwa_rtc_get_le64(rec + 16u) == (uint64_t)OFFSET);
    assert(nuwa_rtc_get_le32(rec + 24u) == 0u);
    assert(nuwa_rtc_get_le32(rec + 28u) == nuwa_rtc_crc32(rec, 28u));

    int64_t off = 0, wall = 0;
    assert(nuwa_rtc_decode_record(rec, RAW, &off, &wall));
    assert(off == OFFSET && wall == WALL);
    assert(nuwa_rtc_decode_record(rec, RAW_ADVANCED, &off, &wall));
    assert(off == OFFSET && wall == WALL + 3600);
    /* The saved counter is part of the record: a smaller current counter is a new power session. */
    assert(!nuwa_rtc_decode_record(rec, RAW - 1u, &off, &wall));
    assert(!nuwa_rtc_encode_record(NULL, RAW, OFFSET));
    assert(!nuwa_rtc_decode_record(NULL, RAW, &off, &wall));
    assert(!nuwa_rtc_decode_record(rec, RAW, NULL, &wall));
    assert(!nuwa_rtc_decode_record(rec, RAW, &off, NULL));
}

static void test_corrupt_and_bounds(void) {
    uint8_t rec[NUWA_RTC_RECORD_BYTES], bad[NUWA_RTC_RECORD_BYTES];
    int64_t off = 0, wall = 0;
    assert(nuwa_rtc_encode_record(rec, RAW, OFFSET));

    memcpy(bad, rec, sizeof bad);
    bad[0] ^= 1u;
    assert(!nuwa_rtc_decode_record(bad, RAW, &off, &wall));

    memcpy(bad, rec, sizeof bad);
    bad[8] ^= 1u;
    assert(!nuwa_rtc_decode_record(bad, RAW, &off, &wall));

    memcpy(bad, rec, sizeof bad);
    bad[28] ^= 1u;
    assert(!nuwa_rtc_decode_record(bad, RAW, &off, &wall));

    memcpy(bad, rec, sizeof bad);
    bad[16] ^= 1u;                 /* payload without a CRC refresh */
    assert(!nuwa_rtc_decode_record(bad, RAW, &off, &wall));

    memset(bad, 0, sizeof bad);
    assert(!nuwa_rtc_decode_record(bad, RAW, &off, &wall));

    /* Structurally valid records whose offset or resulting wall is outside the accepted range. */
    memset(bad, 0, sizeof bad);
    memcpy(bad, NUWA_RTC_OFFSET_MAGIC, 8u);
    nuwa_rtc_put_le32(bad + 8u, NUWA_RTC_OFFSET_VERSION);
    nuwa_rtc_put_le32(bad + 12u, 0u);
    nuwa_rtc_put_le64(bad + 16u, 0u);                 /* wall 0: not plausible */
    nuwa_rtc_put_le32(bad + 28u, nuwa_rtc_crc32(bad, 28u));
    assert(!nuwa_rtc_decode_record(bad, 0u, &off, &wall));

    memset(bad, 0, sizeof bad);
    memcpy(bad, NUWA_RTC_OFFSET_MAGIC, 8u);
    nuwa_rtc_put_le32(bad + 8u, NUWA_RTC_OFFSET_VERSION);
    nuwa_rtc_put_le32(bad + 12u, 0u);
    nuwa_rtc_put_le64(bad + 16u, (uint64_t)(NUWA_RTC_WALL_MAX_SEC + 1));
    nuwa_rtc_put_le32(bad + 28u, nuwa_rtc_crc32(bad, 28u));
    assert(!nuwa_rtc_decode_record(bad, 0u, &off, &wall));

    assert(!nuwa_rtc_encode_record(rec, 0u, 0));
    assert(!nuwa_rtc_encode_record(rec, 0u, NUWA_RTC_WALL_MIN_SEC - 1));
    assert(!nuwa_rtc_encode_record(rec, 0u, NUWA_RTC_WALL_MAX_SEC + 1));
    assert(!nuwa_rtc_encode_record(rec, 0u, NUWA_RTC_OFFSET_MIN_SEC - 1));
    assert(!nuwa_rtc_encode_record(rec, UINT32_MAX, 0));
    assert(nuwa_rtc_encode_record(rec, 0u, NUWA_RTC_WALL_MIN_SEC));
    assert(nuwa_rtc_encode_record(rec, UINT32_MAX, NUWA_RTC_WALL_MIN_SEC - (int64_t)UINT32_MAX));
}

static void test_should_save(void) {
    int64_t next = 0;
    assert(nuwa_rtc_should_save(WALL, RAW, OFFSET, true, &next) == false);
    assert(nuwa_rtc_should_save(WALL + 1, RAW, OFFSET, true, &next) == false);
    assert(nuwa_rtc_should_save(WALL - 1, RAW, OFFSET, true, &next) == false);
    assert(nuwa_rtc_should_save(WALL + NUWA_RTC_JUMP_THRESH, RAW, OFFSET, true, &next));
    assert(next == OFFSET + NUWA_RTC_JUMP_THRESH);
    assert(nuwa_rtc_should_save(WALL - NUWA_RTC_JUMP_THRESH, RAW, OFFSET, true, &next));
    assert(next == OFFSET - NUWA_RTC_JUMP_THRESH);
    assert(nuwa_rtc_should_save(WALL, RAW, OFFSET, false, &next));
    assert(next == OFFSET);
    assert(!nuwa_rtc_should_save(0, RAW, OFFSET, true, &next));
    assert(!nuwa_rtc_should_save(WALL, RAW, OFFSET, true, NULL));
    assert(nuwa_rtc_should_save(WALL, RAW, NUWA_RTC_OFFSET_MIN_SEC - 1, true, &next));
    assert(next == OFFSET);
    assert(nuwa_rtc_should_save(WALL, RAW, NUWA_RTC_WALL_MAX_SEC + 1, true, &next));
    assert(next == OFFSET);
}

static void test_boot_plan(void) {
    uint8_t rec[NUWA_RTC_RECORD_BYTES], bad[NUWA_RTC_RECORD_BYTES];
    int64_t off = -1, wall = -1;
    assert(nuwa_rtc_encode_record(rec, RAW, OFFSET));

    /* A saved wall above the kernel build-date floor is restored. */
    assert(nuwa_rtc_boot_plan(true, rec, RAW, WALL - 10000, &off, &wall) == NUWA_RTC_PLAN_RESTORE);
    assert(off == OFFSET && wall == WALL);
    assert(nuwa_rtc_boot_plan(true, rec, RAW, WALL, &off, &wall) == NUWA_RTC_PLAN_RESTORE);
    assert(off == OFFSET && wall == WALL);
    assert(nuwa_rtc_boot_plan(true, rec, RAW, 0, &off, &wall) == NUWA_RTC_PLAN_RESTORE);
    assert(off == OFFSET && wall == WALL);

    /* A saved wall behind the current calendar must never move it backward. */
    assert(nuwa_rtc_boot_plan(true, rec, RAW, WALL + 1, &off, &wall) == NUWA_RTC_PLAN_CALIBRATE);
    assert(wall == WALL + 1 && off == wall - (int64_t)RAW);

    /* First boot or corrupt record: keep the plausible calendar and calibrate an offset. */
    assert(nuwa_rtc_boot_plan(false, NULL, RAW, WALL, &off, &wall) == NUWA_RTC_PLAN_CALIBRATE);
    assert(wall == WALL && off == OFFSET);
    memcpy(bad, rec, sizeof bad);
    bad[0] ^= 1u;
    assert(nuwa_rtc_boot_plan(true, bad, RAW, WALL, &off, &wall) == NUWA_RTC_PLAN_CALIBRATE);
    assert(wall == WALL && off == OFFSET);

    /* An implausible calendar with no usable record waits for a later set. */
    off = -1; wall = -1;
    assert(nuwa_rtc_boot_plan(false, NULL, RAW, 0, &off, &wall) == NUWA_RTC_PLAN_NONE);
    assert(off == 0 && wall == 0);
    assert(nuwa_rtc_boot_plan(true, bad, RAW, 0, &off, &wall) == NUWA_RTC_PLAN_NONE);
    assert(off == 0 && wall == 0);

    /* A PMIC counter reset restores the saved wall clock and rebases the offset onto the new origin. */
    assert(nuwa_rtc_boot_plan(true, rec, 100u, WALL, &off, &wall) == NUWA_RTC_PLAN_RESTORE_REBASE);
    assert(wall == WALL && off == WALL - 100);
    assert(nuwa_rtc_boot_plan(true, rec, 100u, 0, &off, &wall) == NUWA_RTC_PLAN_RESTORE_REBASE);
    assert(wall == WALL && off == WALL - 100);

    /* Optional output pointers are optional; no record pointer is only accepted with have_record=false. */
    assert(nuwa_rtc_boot_plan(false, NULL, RAW, WALL, NULL, NULL) == NUWA_RTC_PLAN_CALIBRATE);
    assert(nuwa_rtc_boot_plan(true, NULL, RAW, WALL, &off, &wall) == NUWA_RTC_PLAN_CALIBRATE);
    assert(wall == WALL && off == OFFSET);
}

int main(void) {
    test_record_roundtrip();
    test_corrupt_and_bounds();
    test_should_save();
    test_boot_plan();
    puts("PASS nuwa_rtc_offset_host: record, CRC, bounds, reset rejection, save threshold, boot plan");
    return 0;
}
