/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* FastRPC wire helpers and read-only path policy: see NuwaSensorsRpc.h. */
#include "NuwaSensorsRpc.h"

static void put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | (uint64_t)get32(p + 4) << 32;
}

static void clear(uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; ++i) p[i] = 0;
}

uint32_t nspr_context(uint32_t id, uint32_t pd)
{
    return (id << 8) | (pd & 0xffu);
}

uint32_t nspr_sc(uint32_t method, uint32_t in_buffers, uint32_t out_buffers)
{
    return (method & 0xffu) << 24 | (in_buffers & 0xffu) << 16 | (out_buffers & 0xffu) << 8;
}

uint32_t nspr_attach_sc(void)
{
    return nspr_sc(0, 1, 0);
}

void nspr_build_invoke(uint8_t out[NSPR_MESSAGE], int kernel, uint32_t pid, uint32_t tid, uint32_t context, uint32_t handle,
                       uint32_t sc, uint64_t addr, uint64_t size)
{
    if (!out) return;
    put32(out, kernel ? 0 : pid);
    put32(out + 4, tid);
    put64(out + 8, context);
    put32(out + 16, handle);
    put32(out + 20, sc);
    put64(out + 24, addr);
    put64(out + 32, size);
}

int nspr_parse_reply(const uint8_t *data, uint32_t length, uint64_t *context, int32_t *retval)
{
    if (!data || length < NSPR_REPLY) return -1;
    if (context) *context = get64(data);
    if (retval) *retval = (int32_t)get32(data + 8);
    return 0;
}

uint32_t nspr_metadata_size(unsigned buffers)
{
    const uint64_t total = (uint64_t)buffers * 40u + NSPR_FD_BYTES + NSPR_CRC_BYTES;
    return total > 0xffffffffull ? 0xffffffffu : (uint32_t)total;
}

int nspr_build_metadata(uint8_t *out, uint32_t capacity, const NsprArg *args, unsigned count, uint32_t bank, uint64_t arena_pa,
                        uint32_t *used)
{
    if (!out || !args || !count || count > NSPR_MAX_BUFFERS) return -1;
    const uint32_t total = nspr_metadata_size(count);
    if (total > capacity) return -1;
    const uint32_t list = count * 16u;
    const uint32_t pages = list + count * 8u;
    clear(out, total);
    for (uint32_t i = 0; i < count; ++i) {
        put32(out + list + i * 8u + 4, i);
        if (!args[i].length) continue;
        const uint64_t pa = arena_pa + args[i].offset;
        const uint64_t first = pa & ~(uint64_t)(NSPR_PAGE - 1u);
        const uint64_t last = (pa + args[i].length - 1u) & ~(uint64_t)(NSPR_PAGE - 1u);
        put64(out + i * 16u, pa);
        put64(out + i * 16u + 8u, args[i].length);
        put32(out + list + i * 8u, 1);
        put64(out + pages + i * 16u, (uint64_t)(bank & 0xffu) << 32 | first);
        put64(out + pages + i * 16u + 8u, last - first + NSPR_PAGE);
    }
    if (used) *used = total;
    return 0;
}

static int canonical(const char *p)
{
    if (!p || p[0] != '/') return 0;
    if (p[1] == '/' || (p[1] == '.' && (p[2] == 0 || p[2] == '/'))) return 0;
    for (uint32_t i = 0; p[i]; ++i) {
        if (p[i] == '/' && p[i + 1] == '.') return 0;
        if (p[i] == '/' && p[i + 1] == '/') return 0;
    }
    return 1;
}

static int under(const char *path, const char *prefix)
{
    uint32_t i = 0;
    for (; prefix[i]; ++i) if (path[i] != prefix[i]) return 0;
    return path[i] == 0 || path[i] == '/';
}

int nspr_path_allowed(const char *canonical_path)
{
    static const char *const kAllowed[] = {
        "/vendor/etc/sensors",
        "/odm/etc/sensors",
        "/mnt/vendor/persist/sensors",
        "/sys/devices/soc0",
        "/vendor/lib/rfsa/adsp",
        "/odm/lib/rfsa/adsp",
        "/vendor/dsp/sensors",
    };
    if (!canonical(canonical_path)) return 0;
    for (unsigned i = 0; i < sizeof kAllowed / sizeof kAllowed[0]; ++i)
        if (under(canonical_path, kAllowed[i])) return 1;
    return 0;
}
