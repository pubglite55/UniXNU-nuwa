/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/*
 * Board-side voice call control for nuwa (Xiaomi 13 Pro, SM8550) on the native
 * voice lease of drivers/QcomSdx70Baseband. The four callbacks of
 * struct qcom_sdx70_voice_callbacks (ims/QcomSystemCall.inc) drive the call
 * phase, and a local ringback synthesizer produces 48 kHz mono int16 samples
 * while the line is in local ringback.
 *
 * What this is NOT: nuwa has no AudioReach VCPM voice graph, no VOICEMMODE
 * subgraphs and no ACDB calibration in this tree, so no uplink/downlink audio
 * route exists for a call. nuwa_voice_audio_available() is 0, the phase is
 * control state only, and nothing here claims that call audio works.
 *
 * Phase transitions mirror the fuxi reference handlers (QcomCs35l41Audio
 * 0f08ccfda82927be485545274f658854693ce1bb, src/QcomFuxiAudioRt.c
 * qcom_fuxi_audio_on_local_ringback / on_early_media / on_call_grant /
 * on_call_end) without its hardware layer: an active early-media or duplex
 * call is never downgraded to local ringback, a connected duplex call on the
 * same SIM is never downgraded by a repeated early-media, and a stale
 * ringback/early-media off never ends a call that moved on.
 *
 * Ringback: integer-only 450 Hz (ITU/3GPP) 1.0 s tone + 4.0 s silence at
 * 48 kHz, 16 ms fade-in/out, peak 1800 (~-25.2 dBFS), adapted from the fuxi
 * reference include/QcomVoiceRingback.h (BSD-2-Clause-Patent).
 */
#ifndef NUWA_VOICE_CALL_H
#define NUWA_VOICE_CALL_H

#include <stdint.h>
#include "QcomSdx70Baseband.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Call phase, matching the fuxi VCPM phases; control state only. */
enum {
    NuwaVoiceIdle = 0,
    NuwaVoiceLocalRingback = 1,
    NuwaVoiceEarlyMedia = 2,
    NuwaVoiceDuplex = 3
};

#define NUWA_VOICE_SUB_NONE 2u
#define NUWA_VOICE_AUDIO_AVAILABLE 0u

#define NUWA_VOICE_RINGBACK_RATE_HZ 48000u
#define NUWA_VOICE_RINGBACK_ON_FRAMES 48000u
#define NUWA_VOICE_RINGBACK_CYCLE_FRAMES 240000u
#define NUWA_VOICE_RINGBACK_RAMP_FRAMES 768u
#define NUWA_VOICE_RINGBACK_PEAK_I16 1800u

typedef struct {
    uint64_t call;          /* packed XiguaVoiceCall lease token, 0 when none */
    uint32_t phase;         /* NuwaVoiceIdle .. NuwaVoiceDuplex */
    uint32_t sub;           /* 0 SIM 1, 1 SIM 2, NUWA_VOICE_SUB_NONE when idle */
    uint32_t vsid;          /* QCOM_SDX70_VSID_SIM1/SIM2, 0 when idle */
    uint32_t epoch;         /* unpacked lease epoch */
    uint32_t call_id;       /* unpacked lease fields */
    uint32_t state;
    uint32_t direction;
} NuwaVoiceCallState;

/* Provider for qcom_sdx70_config.voice, the nuwa equivalent of the fuxi
 * fuxi_audio_voice_callbacks() provider. Never returns NULL. */
const struct qcom_sdx70_voice_callbacks *nuwa_voice_callbacks(void);

/* 0: this tree has no voice audio route; the phase below is control only. */
uint32_t nuwa_voice_audio_available(void);

void nuwa_voice_call_snapshot(NuwaVoiceCallState *out);

/* Local ringback: returns frames and fills mono int16 @48 kHz while the phase
 * is NuwaVoiceLocalRingback; returns 0 and leaves pcm untouched otherwise. */
void nuwa_voice_ringback_reset(void);
uint32_t nuwa_voice_ringback_fill(int16_t *pcm, uint32_t frames);

/* Mix local ringback into an interleaved stereo int16 @48 kHz buffer: the
 * mono sample is added to both channels with saturation. Returns frames mixed
 * while the phase is NuwaVoiceLocalRingback; returns 0 and leaves stereo
 * untouched otherwise. Shares the ringback frame cursor with the mono fill. */
uint32_t nuwa_voice_mix_ringback(int16_t *stereo, uint32_t frames);

/* Telemetry; the field list is documented at the definition in NuwaVoiceCall.c. */
extern volatile uint32_t native_nuwa_voice[16];

#ifdef __cplusplus
}
#endif
#endif
