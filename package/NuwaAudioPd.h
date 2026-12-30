/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* SM8550 FastRPC static audiopd request, based on the reviewed fuxi transport.
 * The caller supplies an owned, retained DMA page; no physical address is baked in.
 * Pure wire helpers are host-tested independently from GLINK and MMIO. */
#ifndef NUWA_AUDIO_PD_H
#define NUWA_AUDIO_PD_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define NUWA_AUDIO_PD_BYTES 4096u
#define NUWA_AUDIO_PD_OFFSET 0x6000u
#define NUWA_AUDIO_PD_SID 5u
#define NUWA_AUDIO_PD_CONTEXT 0x3a3ULL
#define NUWA_CS35L41_ERROR_MASK 0x800281c0u
#define NUWA_CS35L41_PLL_LOCK 0x2u

typedef struct __attribute__((packed)) {
    uint32_t pid, tid;
    uint64_t context;
    uint32_t handle, scalars;
    uint64_t address, size;
} NuwaAudioPdMessage;
#if defined(__cplusplus)
static_assert(sizeof(NuwaAudioPdMessage) == 40, "FastRPC message ABI");
#else
_Static_assert(sizeof(NuwaAudioPdMessage) == 40, "FastRPC message ABI");
#endif

static inline int nuwa_audio_pd_window(uint64_t pa, uint64_t bytes,
                                      uint64_t output_end, uint64_t capture_begin) {
    if (bytes < NUWA_AUDIO_PD_OFFSET + NUWA_AUDIO_PD_BYTES ||
        output_end > NUWA_AUDIO_PD_OFFSET ||
        capture_begin < NUWA_AUDIO_PD_OFFSET + NUWA_AUDIO_PD_BYTES) return 0;
    if ((pa & 4095u) || pa >= 0x100000000ULL || bytes > 0x100000000ULL - pa) return 0;
    return 1;
}

static inline int nuwa_audio_pd_encode(uint8_t *page, size_t bytes, uint64_t pa,
                                      NuwaAudioPdMessage *message) {
    if (!page || !message || bytes != NUWA_AUDIO_PD_BYTES || (pa & 4095u) ||
        pa >= 0x100000000ULL || bytes > 0x100000000ULL - pa) return 0;
    uint64_t words[26] = {0};
    const uint64_t base = pa | ((uint64_t)NUWA_AUDIO_PD_SID << 32);
    /* remote_arg[3], invoke_buf[3], phy_page, in0, NUL-terminated name, empty pages. */
    words[0] = base + 128; words[1] = 12;
    words[2] = base + 160; words[3] = 8;
    words[4] = base + 192; words[5] = 16;
    words[6] = 1; words[7] = 1; words[8] = 1;
    words[9] = base; words[10] = bytes;
    words[16] = 1002ULL | (8ULL << 32);
    words[20] = 0x0064706f69647561ULL; /* audiopd\0 */
    memset(page, 0, bytes);
    memcpy(page, words, sizeof(words));
    message->pid = message->tid = 1002;
    message->context = NUWA_AUDIO_PD_CONTEXT;
    message->handle = 1;
    message->scalars = (8u << 24) | (3u << 16); /* INIT_CREATE_STATIC, three inputs */
    message->address = base;
    message->size = bytes;
    return 1;
}

/* FastRPC legacy/v2 replies share the context+retval prefix. Ignore other requests.
 * Read the wire with memcpy: a GLINK message need not be naturally aligned. */
static inline int nuwa_audio_pd_result(const uint8_t *data, size_t length, int32_t *result) {
    uint64_t context;
    if (!data || !result || length < 12) return 0;
    memcpy(&context, data, 8);
    if (context != NUWA_AUDIO_PD_CONTEXT) return 0;
    memcpy(result, data + 8, 4);
    return 1;
}
#endif
