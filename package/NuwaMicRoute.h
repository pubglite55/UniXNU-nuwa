/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Pure C microphone route contract for nuwa (SM8550) WCD938x capture.
 *
 * audio-mic mode map (boot argument audio-mic, opt-in, default 0):
 *   0  AMIC1/ADC1 mono, the existing production path (must stay byte-compatible)
 *   1  AMIC5/ADC4 mono diagnostic (opt-in scaffold; hardware mapping unverified)
 *   2  AMIC1 + AMIC5 dual channel capture, 2ch interleaved (opt-in scaffold)
 *
 * The HAL/ABI input ring remains mono (SHENG_AUDIO_IN_CHANNELS = 1). Dual-channel
 * capture therefore keeps the 2ch graph and diagnostics for both channels while
 * the HAL ring receives channel 0 (AMIC1) only; no synthetic samples are created.
 */
#ifndef NUWA_MIC_ROUTE_H
#define NUWA_MIC_ROUTE_H
#include <stdint.h>
#include "ShengAudioReach.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NUWA_MIC_RATE 48000u
#define NUWA_MIC_BITS 16u
#define NUWA_MIC_MODE_DEFAULT 0u
#define NUWA_MIC_MODE_AMIC1 0u
#define NUWA_MIC_MODE_AMIC5 1u
#define NUWA_MIC_MODE_DUAL 2u
#define NUWA_MIC_MODE_MAX NUWA_MIC_MODE_DUAL
#define NUWA_MIC_MODE_COUNT 3u

/* Invalid boot argument values fall back to the unchanged default route. */
static inline unsigned nuwa_mic_mode_sanitize(unsigned mode)
{
    return mode <= NUWA_MIC_MODE_MAX ? mode : NUWA_MIC_MODE_DEFAULT;
}

static inline unsigned nuwa_mic_channels(unsigned mode)
{
    return nuwa_mic_mode_sanitize(mode) == NUWA_MIC_MODE_DUAL ? 2u : 1u;
}

/* ar_config_mic_device() channel_mask: bit 0 is the first active codec DMA channel. */
static inline uint32_t nuwa_mic_channel_mask(unsigned mode)
{
    return nuwa_mic_mode_sanitize(mode) == NUWA_MIC_MODE_DUAL ? 0x3u : 0x1u;
}

static inline ArFormat nuwa_mic_format(unsigned mode)
{
    ArFormat f;
    f.rate = NUWA_MIC_RATE;
    f.bits = NUWA_MIC_BITS;
    f.channels = (uint16_t)nuwa_mic_channels(mode);
    return f;
}

static inline uint32_t nuwa_mic_period_bytes(unsigned mode, uint32_t frames)
{
    return frames * (uint32_t)nuwa_mic_channels(mode) * 2u;
}

static inline uint32_t nuwa_mic_frames_from_bytes(uint32_t bytes, unsigned mode)
{
    const unsigned channels = nuwa_mic_channels(mode);
    return channels ? bytes / (channels * 2u) : 0u;
}

/* Aligns a returned capture offset down to a whole interleaved frame boundary (2 B mono, 4 B stereo). */
static inline uint32_t nuwa_mic_align_offset(uint32_t offset, unsigned channels, uint32_t capBytes)
{
    if (channels != 2u) channels = 1u;
    if (offset >= capBytes) return 0u;
    const uint32_t frameBytes = channels * 2u;
    return offset & ~(frameBytes - 1u);
}

static inline unsigned nuwa_mic_boot_mode(int present, unsigned raw)
{
    return present ? nuwa_mic_mode_sanitize(raw) : NUWA_MIC_MODE_DEFAULT;
}

#ifdef __cplusplus
}
#endif
#endif
