/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* The read-only file pack the sensor PD would read through FastRPC (NuwaSensorsRpc.h): the phone's /vendor/etc/sensors,
 * /odm/etc/sensors, /mnt/vendor/persist/sensors and /sys/devices/soc0 pulled once from stock and packed on the host into one
 * little-endian file (SSCPACK1). The kernel never contains vendor files: without a pack every open fails and the paths the DSP
 * asks for are logged. Portable C, no library calls. Layout:
 *   +0   "SSCPACK1"
 *   +8   u32 entries, u32 names (bytes of the name area)
 *   +16  u64 total (the size of the file)
 *   +24  u32 sum (of the bytes of the table and the names), u32 zero
 *   +32  entries: u64 offset, u64 size, u32 name (offset into the name area), u32 flags (1: a directory); sorted by name
 *   then the names (NUL terminated absolute paths), then the files' bytes. */
#ifndef NUWA_SENSORS_PACK_H
#define NUWA_SENSORS_PACK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum {
    NSPK_HEADER = 32, NSPK_ENTRY = 24, NSPK_MAX_ENTRIES = 8192, NSPK_MAX_NAMES = 0x100000,
    NSPK_PATH = 256, NSPK_DIRECTORY = 1,
};

typedef struct {
    uint32_t count, names, sum;
    uint64_t total;
} NspkHeader;

/* 0 and the header's fields, -1 when it is not a pack header. */
int nspk_header(const uint8_t *bytes, uint32_t length, NspkHeader *out);
/* The bytes of the table and the names that follow the header. */
uint32_t nspk_table_bytes(const NspkHeader *h);

typedef struct {
    const uint8_t *table;   /* the entries, then the names */
    uint32_t count, names;
    uint64_t total;
} NspkPack;

/* Checks the whole table (sum, sorted names, every name terminated, every file inside total): 0, or -1. A zeroed NspkPack is
 * the empty pack: every lookup misses. */
int nspk_open(NspkPack *p, const NspkHeader *h, const uint8_t *table);

typedef struct {
    uint64_t offset, size;
    const char *name;
    uint32_t flags;
} NspkEntry;

void nspk_entry(const NspkPack *p, uint32_t index, NspkEntry *out);
/* The index of a canonical path, -1 when it is not there. */
int nspk_find(const NspkPack *p, const char *path);
/* A DSP path (length bytes, NUL terminated or not) made canonical: absolute, single slashes, no "." segment, no trailing
 * slash, and the aliases the DSP may use: /system/vendor/... is /vendor/..., /persist/... is /mnt/vendor/persist/....
 * The length, or -1 for a relative path, "..", or one that does not fit. */
int nspk_path(const char *in, uint32_t length, char *out, uint32_t capacity);
/* The next direct child of directory dir: *cursor starts at 0; 1 and the child (leaf: its last segment), 0 at the end. */
int nspk_child(const NspkPack *p, uint32_t dir, uint32_t *cursor, NspkEntry *child, const char **leaf);

#ifdef __cplusplus
}
#endif
#endif
