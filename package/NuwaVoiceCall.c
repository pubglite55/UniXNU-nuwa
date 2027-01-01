/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Board-side call/voice control, see NuwaVoiceCall.h. No MMIO, no audio graph. */
#include "NuwaVoiceCall.h"

/*
 * native_nuwa_voice[16]:
 *  [0] phase (NuwaVoiceIdle .. NuwaVoiceDuplex)
 *  [1] sub (0 SIM 1, 1 SIM 2, NUWA_VOICE_SUB_NONE when idle)
 *  [2] vsid of the current line
 *  [3] call grants accepted
 *  [4] early media activations
 *  [5] early media withdrawals
 *  [6] local ringback activations
 *  [7] local ringback withdrawals
 *  [8] call ends
 *  [9] callbacks rejected (invalid SIM slot)
 *  [10] voice audio route available (always 0 here)
 *  [11] lease inconsistencies (zero lease, epoch or slot mismatch, wrong VSID)
 *  [12] ringback frames generated
 *  [13] stale transitions ignored (no downgrade, stale off)
 *  [14] lease epoch, [15] lease id | state << 8 | direction << 16 | sub << 24
 */
volatile uint32_t native_nuwa_voice[16] = {NuwaVoiceIdle, NUWA_VOICE_SUB_NONE, 0u,
                                           0u, 0u, 0u, 0u, 0u, 0u, 0u,
                                           NUWA_VOICE_AUDIO_AVAILABLE};

static volatile uint64_t g_call;
static volatile uint32_t g_phase, g_sub = NUWA_VOICE_SUB_NONE, g_vsid;
static volatile uint32_t g_epoch, g_id, g_state, g_direction;
static volatile uint32_t g_ring_frame;

static uint32_t load(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static void store(volatile uint32_t *p, uint32_t value)
{
    __atomic_store_n(p, value, __ATOMIC_RELEASE);
}

static void bump(unsigned index)
{
    __atomic_add_fetch(&native_nuwa_voice[index], 1u, __ATOMIC_RELAXED);
}

/* Record the lease token and VSID without letting a bad field change the phase:
 * the reference fuxi handlers dispatch on the SIM slot and log only. */
static void note_lease(uint64_t packed, unsigned sub, uint32_t vsid)
{
    if (!packed) {
        bump(11);
        return;
    }
    const uint32_t epoch = (uint32_t)(packed >> 32);
    const uint32_t low = (uint32_t)packed;
    const uint32_t slot = (low >> 24) & 0xffu;
    if (!epoch || slot > 1u || slot != sub) bump(11);
    if (vsid != qcom_sdx70_vsid_for_sub(sub)) bump(11);
}

static void set_phase(uint32_t phase, uint32_t sub, uint32_t vsid, uint64_t packed)
{
    const uint32_t epoch = packed ? (uint32_t)(packed >> 32) : 0u;
    const uint32_t low = packed ? (uint32_t)packed : 0u;
    if (phase == NuwaVoiceLocalRingback && load(&g_phase) != NuwaVoiceLocalRingback)
        store(&g_ring_frame, 0u);
    store(&g_phase, phase);
    store(&g_sub, sub);
    store(&g_vsid, vsid);
    __atomic_store_n(&g_call, packed, __ATOMIC_RELEASE);
    store(&g_epoch, epoch);
    store(&g_id, low & 0xffu);
    store(&g_state, (low >> 8) & 0xffu);
    store(&g_direction, (low >> 16) & 0xffu);
    store(&native_nuwa_voice[0], phase);
    store(&native_nuwa_voice[1], sub);
    store(&native_nuwa_voice[2], vsid);
    store(&native_nuwa_voice[14], epoch);
    store(&native_nuwa_voice[15], low);
}

static void on_local_ringback(void *ctx, uint64_t packed, unsigned sub, bool active)
{
    (void)ctx;
    if (sub > 1u) {
        bump(9);
        return;
    }
    const uint32_t phase = load(&g_phase);
    if (active) {
        note_lease(packed, sub, qcom_sdx70_vsid_for_sub(sub));
        if (phase == NuwaVoiceEarlyMedia || phase == NuwaVoiceDuplex) {
            bump(13);
            return;
        }
        bump(6);
        set_phase(NuwaVoiceLocalRingback, sub, qcom_sdx70_vsid_for_sub(sub), packed);
        return;
    }
    if (phase != NuwaVoiceLocalRingback) {
        bump(13);
        return;
    }
    bump(7);
    set_phase(NuwaVoiceIdle, NUWA_VOICE_SUB_NONE, 0u, 0u);
}

static void on_early_media(void *ctx, uint64_t packed, unsigned sub, uint32_t vsid, bool active)
{
    (void)ctx;
    if (sub > 1u) {
        bump(9);
        return;
    }
    const uint32_t phase = load(&g_phase);
    if (active) {
        note_lease(packed, sub, vsid);
        if (phase == NuwaVoiceDuplex && load(&g_sub) == sub) {
            bump(13);
            return;
        }
        bump(4);
        set_phase(NuwaVoiceEarlyMedia, sub, vsid, packed);
        return;
    }
    if (phase != NuwaVoiceEarlyMedia) {
        bump(13);
        return;
    }
    bump(5);
    set_phase(NuwaVoiceIdle, NUWA_VOICE_SUB_NONE, 0u, 0u);
}

static void on_call_grant(void *ctx, uint64_t packed, unsigned sub, uint32_t vsid)
{
    (void)ctx;
    if (sub > 1u) {
        bump(9);
        return;
    }
    note_lease(packed, sub, vsid);
    bump(3);
    set_phase(NuwaVoiceDuplex, sub, vsid, packed);
}

static void on_call_end(void *ctx)
{
    (void)ctx;
    bump(8);
    set_phase(NuwaVoiceIdle, NUWA_VOICE_SUB_NONE, 0u, 0u);
}

static const struct qcom_sdx70_voice_callbacks g_callbacks = {
    .context = 0,
    .on_local_ringback = on_local_ringback,
    .on_early_media = on_early_media,
    .on_call_grant = on_call_grant,
    .on_call_end = on_call_end,
};

const struct qcom_sdx70_voice_callbacks *nuwa_voice_callbacks(void)
{
    return &g_callbacks;
}

uint32_t nuwa_voice_audio_available(void)
{
    return NUWA_VOICE_AUDIO_AVAILABLE;
}

void nuwa_voice_call_snapshot(NuwaVoiceCallState *out)
{
    if (!out) return;
    out->call = __atomic_load_n(&g_call, __ATOMIC_ACQUIRE);
    out->phase = load(&g_phase);
    out->sub = load(&g_sub);
    out->vsid = load(&g_vsid);
    out->epoch = load(&g_epoch);
    out->call_id = load(&g_id);
    out->state = load(&g_state);
    out->direction = load(&g_direction);
}

void nuwa_voice_ringback_reset(void)
{
    store(&g_ring_frame, 0u);
}

/* 450 Hz / 48 kHz = 3/320 cycles per frame; one tone second then four silent
 * seconds, 768-frame ramp at both ends, integer only (no FP, no NEON). */
static int16_t ringback_sample(uint32_t i)
{
    if (i >= NUWA_VOICE_RINGBACK_ON_FRAMES) return 0;
    const uint32_t phase = (i * 3u) % 320u;
    const uint32_t x = phase % 160u;
    const uint32_t prod = x * (160u - x);
    uint32_t ramp = NUWA_VOICE_RINGBACK_RAMP_FRAMES;
    if (i < NUWA_VOICE_RINGBACK_RAMP_FRAMES) ramp = i;
    else if ((NUWA_VOICE_RINGBACK_ON_FRAMES - 1u - i) < NUWA_VOICE_RINGBACK_RAMP_FRAMES)
        ramp = NUWA_VOICE_RINGBACK_ON_FRAMES - 1u - i;
    const uint64_t num = (uint64_t)NUWA_VOICE_RINGBACK_PEAK_I16 * 16u * prod * ramp;
    const uint64_t den = (uint64_t)(5u * 160u * 160u - 4u * prod) * NUWA_VOICE_RINGBACK_RAMP_FRAMES;
    const int32_t mag = (int32_t)(num / den);
    return (int16_t)(phase >= 160u ? -mag : mag);
}

uint32_t nuwa_voice_ringback_fill(int16_t *pcm, uint32_t frames)
{
    if (!pcm || !frames || load(&g_phase) != NuwaVoiceLocalRingback) return 0u;
    uint32_t frame = load(&g_ring_frame);
    for (uint32_t f = 0u; f < frames; ++f) {
        const uint32_t i = frame;
        if (++frame >= NUWA_VOICE_RINGBACK_CYCLE_FRAMES) frame = 0u;
        pcm[f] = ringback_sample(i);
    }
    store(&g_ring_frame, frame);
    __atomic_add_fetch(&native_nuwa_voice[12], frames, __ATOMIC_RELAXED);
    return frames;
}

uint32_t nuwa_voice_mix_ringback(int16_t *stereo, uint32_t frames)
{
    if (!stereo || !frames || load(&g_phase) != NuwaVoiceLocalRingback) return 0u;
    uint32_t frame = load(&g_ring_frame);
    for (uint32_t f = 0u; f < frames; ++f) {
        const int32_t sample = ringback_sample(frame);
        if (++frame >= NUWA_VOICE_RINGBACK_CYCLE_FRAMES) frame = 0u;
        for (unsigned ch = 0u; ch < 2u; ++ch) {
            const int32_t sum = (int32_t)stereo[2u * f + ch] + sample;
            stereo[2u * f + ch] = (int16_t)(sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
        }
    }
    store(&g_ring_frame, frame);
    __atomic_add_fetch(&native_nuwa_voice[12], frames, __ATOMIC_RELAXED);
    return frames;
}
