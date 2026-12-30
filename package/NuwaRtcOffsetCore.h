/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Pure C11 core for PMK8550 RTC wall-clock offset persistence (/private/var/db/unixnu-rtc-offset).
 * The PMK8550 SPMI hardware RTC stays strictly read-only; offset = wall_sec - raw_sec is persisted
 * in a 32-byte record with magic + version + saved raw counter + IEEE CRC32 and plausible wall-clock
 * bounds [2023-01-01, 2040-01-01]. The saved raw counter rejects an offset from an earlier PMIC power
 * session (counter reset), and the boot plan never moves the calendar backward. */
#ifndef NUWA_RTC_OFFSET_CORE_H
#define NUWA_RTC_OFFSET_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_RTC_OFFSET_MAGIC   "NUWARTC1"
#define NUWA_RTC_OFFSET_VERSION 1u
#define NUWA_RTC_RECORD_BYTES   32u
/* Plausible wall clock bounds: 2023-01-01T00:00:00Z .. 2040-01-01T00:00:00Z */
#define NUWA_RTC_WALL_MIN_SEC   1672531200LL
#define NUWA_RTC_WALL_MAX_SEC   2208988800LL
/* Valid offsets keep wall = raw (0..UINT32_MAX) + offset inside [MIN, MAX]. */
#define NUWA_RTC_OFFSET_MIN_SEC (-4294967295LL)
#define NUWA_RTC_JUMP_THRESH    2LL

static inline uint32_t nuwa_rtc_crc32(const uint8_t *data, size_t len) {
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; ++i) {
		crc ^= data[i];
		for (unsigned b = 0; b < 8u; ++b) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}
	return ~crc;
}

static inline void nuwa_rtc_put_le32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void nuwa_rtc_put_le64(uint8_t *p, uint64_t v) {
	nuwa_rtc_put_le32(p, (uint32_t)v);
	nuwa_rtc_put_le32(p + 4, (uint32_t)(v >> 32));
}
static inline uint32_t nuwa_rtc_get_le32(const uint8_t *p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t nuwa_rtc_get_le64(const uint8_t *p) {
	return (uint64_t)nuwa_rtc_get_le32(p) | ((uint64_t)nuwa_rtc_get_le32(p + 4) << 32);
}

static inline bool nuwa_rtc_wall_plausible(int64_t wall_sec) {
	return wall_sec >= NUWA_RTC_WALL_MIN_SEC && wall_sec <= NUWA_RTC_WALL_MAX_SEC;
}

static inline bool nuwa_rtc_offset_in_range(int64_t offset_sec) {
	return offset_sec >= NUWA_RTC_OFFSET_MIN_SEC && offset_sec <= NUWA_RTC_WALL_MAX_SEC;
}

/* Encode 32-byte record: [0..7]=magic, [8..11]=version, [12..15]=saved_raw,
 * [16..23]=offset_sec (int64 LE), [24..27]=reserved, [28..31]=crc32. */
static inline bool nuwa_rtc_encode_record(uint8_t out[NUWA_RTC_RECORD_BYTES],
                                          uint32_t raw_sec, int64_t offset_sec) {
	if (!out || !nuwa_rtc_offset_in_range(offset_sec)) return false;
	const int64_t wall = (int64_t)raw_sec + offset_sec;
	if (!nuwa_rtc_wall_plausible(wall)) return false;
	memset(out, 0, NUWA_RTC_RECORD_BYTES);
	memcpy(out, NUWA_RTC_OFFSET_MAGIC, 8u);
	nuwa_rtc_put_le32(out + 8u, NUWA_RTC_OFFSET_VERSION);
	nuwa_rtc_put_le32(out + 12u, raw_sec);
	nuwa_rtc_put_le64(out + 16u, (uint64_t)offset_sec);
	nuwa_rtc_put_le32(out + 24u, 0u);
	nuwa_rtc_put_le32(out + 28u, nuwa_rtc_crc32(out, 28u));
	return true;
}

static inline bool nuwa_rtc_decode_record_any(const uint8_t in[NUWA_RTC_RECORD_BYTES],
                                              uint32_t *out_saved_raw,
                                              int64_t *out_offset) {
	if (!in || !out_saved_raw || !out_offset) return false;
	if (memcmp(in, NUWA_RTC_OFFSET_MAGIC, 8u) != 0) return false;
	if (nuwa_rtc_get_le32(in + 8u) != NUWA_RTC_OFFSET_VERSION) return false;
	if (nuwa_rtc_get_le32(in + 28u) != nuwa_rtc_crc32(in, 28u)) return false;
	const uint32_t saved_raw = nuwa_rtc_get_le32(in + 12u);
	const int64_t off = (int64_t)nuwa_rtc_get_le64(in + 16u);
	if (!nuwa_rtc_offset_in_range(off)) return false;
	const int64_t saved_wall = (int64_t)saved_raw + off;
	if (!nuwa_rtc_wall_plausible(saved_wall)) return false;
	*out_saved_raw = saved_raw;
	*out_offset = off;
	return true;
}

static inline bool nuwa_rtc_decode_record(const uint8_t in[NUWA_RTC_RECORD_BYTES],
                                          uint32_t cur_raw_sec, int64_t *out_offset,
                                          int64_t *out_wall) {
	if (!in || !out_offset || !out_wall) return false;
	uint32_t saved_raw = 0;
	int64_t off = 0;
	if (!nuwa_rtc_decode_record_any(in, &saved_raw, &off)) return false;
	/* A smaller current counter means the PMIC counter restarted: the saved offset belongs to
	 * another power session and must not be applied to the new counter origin. */
	if (cur_raw_sec < saved_raw) return false;
	const int64_t wall = (int64_t)cur_raw_sec + off;
	if (!nuwa_rtc_wall_plausible(wall)) return false;
	*out_offset = off;
	*out_wall = wall;
	return true;
}

static inline bool nuwa_rtc_should_save(int64_t cur_wall_sec, uint32_t cur_raw_sec,
                                        int64_t cur_offset, bool has_offset,
                                        int64_t *new_offset) {
	if (!new_offset || !nuwa_rtc_wall_plausible(cur_wall_sec)) return false;
	if (!has_offset || !nuwa_rtc_offset_in_range(cur_offset)) {
		const int64_t off = cur_wall_sec - (int64_t)cur_raw_sec;
		if (!nuwa_rtc_offset_in_range(off)) return false;
		*new_offset = off;
		return true;
	}
	const int64_t expected = (int64_t)cur_raw_sec + cur_offset;
	int64_t diff = cur_wall_sec - expected;
	if (diff < 0) diff = -diff;
	if (diff >= NUWA_RTC_JUMP_THRESH) {
		const int64_t off = cur_wall_sec - (int64_t)cur_raw_sec;
		if (!nuwa_rtc_offset_in_range(off)) return false;
		*new_offset = off;
		return true;
	}
	return false;
}

typedef enum {
	NUWA_RTC_PLAN_NONE = 0,       /* calendar implausible and no usable offset: wait for a set */
	NUWA_RTC_PLAN_RESTORE = 1,    /* apply saved wall (only when >= current calendar) */
	NUWA_RTC_PLAN_CALIBRATE = 2,  /* first boot/stale/corrupt: keep calendar, save fresh offset */
	NUWA_RTC_PLAN_RESTORE_REBASE = 3 /* saved wall restored after counter reset; rebase offset */
} nuwa_rtc_plan_t;

/* Decide what a boot should do with the current calendar and optional offset record.
 * A valid saved wall is restored only when it is plausible and not behind the current calendar
 * (the kernel build-date floor), so boot never moves the clock backward or jumps on first boot.
 * Otherwise a plausible current calendar is adopted as-is and a fresh offset is calibrated. */
static inline nuwa_rtc_plan_t nuwa_rtc_boot_plan(bool have_record,
                                                 const uint8_t record[NUWA_RTC_RECORD_BYTES],
                                                 uint32_t cur_raw_sec,
                                                 int64_t cur_calendar_sec,
                                                 int64_t *out_offset,
                                                 int64_t *out_wall) {
	if (out_offset) *out_offset = 0;
	if (out_wall) *out_wall = 0;
	int64_t off = 0, wall = 0;
	if (have_record && record &&
	    nuwa_rtc_decode_record(record, cur_raw_sec, &off, &wall) &&
	    wall >= cur_calendar_sec) {
		if (out_offset) *out_offset = off;
		if (out_wall) *out_wall = wall;
		return NUWA_RTC_PLAN_RESTORE;
	}
	/* Power-off can reset the PMIC counter below the saved origin. Restore the saved wall clock
	 * and rebase the offset onto the new counter origin instead of discarding the record. */
	if (have_record && record) {
		uint32_t saved_raw = 0;
		int64_t saved_off = 0;
		if (nuwa_rtc_decode_record_any(record, &saved_raw, &saved_off)) {
			const int64_t saved_wall = (int64_t)saved_raw + saved_off;
			const int64_t rebased_off = saved_wall - (int64_t)cur_raw_sec;
			if (saved_wall >= cur_calendar_sec && nuwa_rtc_offset_in_range(rebased_off)) {
				if (out_offset) *out_offset = rebased_off;
				if (out_wall) *out_wall = saved_wall;
				return NUWA_RTC_PLAN_RESTORE_REBASE;
			}
		}
	}
	if (nuwa_rtc_wall_plausible(cur_calendar_sec)) {
		const int64_t new_off = cur_calendar_sec - (int64_t)cur_raw_sec;
		if (nuwa_rtc_offset_in_range(new_off)) {
			if (out_offset) *out_offset = new_off;
			if (out_wall) *out_wall = cur_calendar_sec;
			return NUWA_RTC_PLAN_CALIBRATE;
		}
	}
	return NUWA_RTC_PLAN_NONE;
}

#ifdef __cplusplus
}
#endif
#endif
