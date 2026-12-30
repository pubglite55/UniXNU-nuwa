/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Nuwa fixed-point 48 kHz speaker enhancement (dual Cirrus Logic CS35L41 path).
 *
 * Adapted from the sheng fixed-point speaker effects engine (package/ShengSpeakerEffects.h) and
 * upstream #188 ideas: a 95 Hz second-order high-pass protects the speaker from excursion, two
 * voicing biquads shape presence, a complementary 220 Hz split feeds a stereo-linked
 * reduction-only compressor, mode 3 widens only the upper band, and a linked -1 dBFS peak limiter
 * bounds digital peaks. No floating point, allocation, or external library calls: this header is
 * safe for a kernel translation unit built with -mgeneral-regs-only.
 *
 * Modes (boot argument audio-eq, default 0 safe bypass):
 *   0 original, bit-exact bypass when settled
 *   1 balanced voicing
 *   2 dialogue voicing
 *   3 balanced voicing with upper-band width 1.2
 *
 * Filter state is Q30 and the sample path stays in Q8 through the filters. Digital limiting is
 * not a measured acoustic excursion/temperature model; hardware boost/thermal limits remain in
 * NuwaCs35l41.c and the amplifier fault policy in NuwaCs35l41.h. */
#ifndef NUWA_AUDIO_DSP_H
#define NUWA_AUDIO_DSP_H
#include <stdint.h>

#define NUWA_DSP_MODES 4u
#define NUWA_DSP_FADE 480u
#define NUWA_DSP_Q30 1073741824LL
#define NUWA_DSP_RATE 48000u

/* [mode - 1][band][b0, b1, b2, a1, a2] in Q30, denominator Q30 + a1 z^-1 + a2 z^-2.
 * Band 0 (all modes) is a 48 kHz 2nd-order Butterworth high-pass at 95 Hz:
 *   w0 = 2*pi*95/48000, Q = 1/sqrt(2), RBJ high-pass normalized to a0.
 * Bands 1 and 2 are the sheng balanced/dialogue voicing biquads (mode 3 reuses balanced). */
static const int64_t nuwa_dsp_coeff[3][3][5] = {
    {{1064341580LL, -2128683160LL, 1064341580LL, -2128600863LL, 1055023634LL},
     {1036111985LL, -1500443971LL, 636861115LL, -1500443971LL, 599231276LL},
     {1070783744LL, -2091468009LL, 1022297956LL, -2091468009LL, 1019339875LL}},
    {{1064341580LL, -2128683160LL, 1064341580LL, -2128600863LL, 1055023634LL},
     {1068788422LL, -2098191619LL, 1030527197LL, -2098191619LL, 1025573795LL},
     {997503449LL, -927121967LL, 408620539LL, -927121967LL, 332382164LL}},
    {{1064341580LL, -2128683160LL, 1064341580LL, -2128600863LL, 1055023634LL},
     {1036111985LL, -1500443971LL, 636861115LL, -1500443971LL, 599231276LL},
     {1070783744LL, -2091468009LL, 1022297956LL, -2091468009LL, 1019339875LL}},
};

typedef struct {int32_t x1, x2, y1, y2;} NuwaDspBiquad;
typedef struct {
    NuwaDspBiquad band[2][3];
    int32_t low[2], envelope[2];
    uint32_t gain[2];
} NuwaDspBank;
typedef struct {
    NuwaDspBank active, old;
    uint64_t next_period;
    uint32_t valid, mode, old_mode, fade, limiter_q16;
} NuwaAudioDsp;

static inline int32_t nuwa_dsp_clamp(int64_t x, int32_t bound) {
    return x > bound ? bound : x < -bound ? -bound : (int32_t)x;
}

static inline int32_t nuwa_dsp_biquad(NuwaDspBiquad *s, int32_t x, const int64_t *c) {
    const int64_t a = c[0] * x + c[1] * s->x1 + c[2] * s->x2 - c[3] * s->y1 - c[4] * s->y2;
    /* Q8 samples retain low-level filter precision; bound state to keep Q30 arithmetic in int64. */
    const int32_t y = nuwa_dsp_clamp(a / NUWA_DSP_Q30, 1 << 27);
    s->x2 = s->x1;
    s->x1 = x;
    s->y2 = s->y1;
    s->y1 = y;
    return y;
}

/* Piecewise gain law approximates a 2:1 dB compressor at octave envelope ratios.
 * Stereo linking keeps a loud source from moving across the stereo image. */
static inline uint32_t nuwa_dsp_compressor_gain(int32_t envelope, int32_t threshold) {
    static const uint32_t gains[] = {65536, 46341, 32768, 23170, 16384, 11585, 8192};
    if (envelope <= threshold || threshold <= 0) return 65536;
    int64_t lower = threshold;
    for (unsigned i = 0; i < 6; ++i) {
        if (envelope <= lower * 2)
            return gains[i] - (uint32_t)(((int64_t)(gains[i] - gains[i + 1]) * (envelope - lower)) / lower);
        lower *= 2;
    }
    return 8192;
}

static inline void nuwa_dsp_frame(NuwaDspBank *s, uint32_t mode, int32_t *l, int32_t *r, uint32_t volume_q24) {
    if (!mode) return;
    for (unsigned b = 0; b < 3; ++b) {
        *l = nuwa_dsp_biquad(&s->band[0][b], *l, nuwa_dsp_coeff[mode - 1][b]);
        *r = nuwa_dsp_biquad(&s->band[1][b], *r, nuwa_dsp_coeff[mode - 1][b]);
    }
    /* Complementary 220 Hz first-order split: low + high reconstructs the signal. Reduction only. */
    const int32_t input[2] = {*l, *r};
    int32_t low[2], high[2];
    for (unsigned ch = 0; ch < 2; ++ch) {
        s->low[ch] += (int32_t)(((int64_t)(input[ch] - s->low[ch]) * 30480318) / NUWA_DSP_Q30);
        low[ch] = s->low[ch];
        high[ch] = input[ch] - low[ch];
    }
    uint32_t gain[2];
    for (unsigned b = 0; b < 2; ++b) {
        const int32_t x = b ? high[0] : low[0], y = b ? high[1] : low[1];
        int32_t peak = x < 0 ? -x : x;
        const int32_t other = y < 0 ? -y : y;
        if (other > peak) peak = other;
        const int32_t delta = peak - s->envelope[b];
        s->envelope[b] += delta >= 0 ? (delta + 239) / 240 : (delta - 7199) / 7200; /* 5 ms attack, 150 ms release */
        const int32_t base = b ? (mode == 2 ? 4096 : 16384) : 8192;
        int32_t threshold = (int32_t)(((int64_t)base * 256 * volume_q24) / (1 << 24));
        if (threshold < 256) threshold = 256;
        const uint32_t target = nuwa_dsp_compressor_gain(s->envelope[b], threshold);
        const uint32_t before = s->gain[b] ? s->gain[b] : 65536;
        int32_t step = ((int32_t)target - (int32_t)before) / 240;
        if (!step && target != before) step = target > before ? 1 : -1;
        gain[b] = s->gain[b] = (uint32_t)((int32_t)before + step);
    }
    for (unsigned ch = 0; ch < 2; ++ch) {
        low[ch] = (int32_t)(((int64_t)low[ch] * gain[0]) / 65536);
        high[ch] = (int32_t)(((int64_t)high[ch] * gain[1]) / 65536);
    }
    if (mode == 3) { /* Widen only above the 220 Hz split; keep bass positions stable (width 1.2). */
        const int32_t mid = (high[0] + high[1]) / 2, side = (high[0] - high[1]) / 2;
        high[0] = mid * 5 / 6 + side;
        high[1] = mid * 5 / 6 - side;
    }
    *l = low[0] + high[0];
    *r = low[1] + high[1];
}

static inline void nuwa_dsp_reset(NuwaAudioDsp *s) {
    if (!s) return;
    uint8_t *p = (uint8_t *)s;
    for (unsigned i = 0; i < sizeof *s; ++i) p[i] = 0;
}

static inline void nuwa_dsp_process(NuwaAudioDsp *s, int16_t *pcm, uint32_t frames, uint64_t period,
                                    uint32_t mode, uint32_t volume_q24) {
    if (!s || !pcm || !frames) return;
    if (volume_q24 > (1u << 24)) volume_q24 = 1u << 24;
    if (mode >= NUWA_DSP_MODES) mode = 0;
    if (!s->valid || s->next_period != period) {
        nuwa_dsp_reset(s);
        s->mode = s->old_mode = mode;
        s->limiter_q16 = 65536;
    } else if (mode != s->mode) {
        s->old = s->active;
        s->old_mode = s->mode;
        s->mode = mode;
        s->fade = NUWA_DSP_FADE;
        uint8_t *p = (uint8_t *)&s->active;
        for (unsigned i = 0; i < sizeof s->active; ++i) p[i] = 0;
    }
    if (!mode && !s->fade) {
        s->next_period = period + 1;
        s->valid = 1;
        return;
    }
    for (uint32_t i = 0; i < frames; ++i) {
        int32_t l = (int32_t)pcm[2 * i] * 256, r = (int32_t)pcm[2 * i + 1] * 256;
        int32_t ol = l, orr = r;
        nuwa_dsp_frame(&s->active, s->mode, &l, &r, volume_q24);
        if (s->fade) {
            nuwa_dsp_frame(&s->old, s->old_mode, &ol, &orr, volume_q24);
            l = (int32_t)(((int64_t)l * (NUWA_DSP_FADE - s->fade) + (int64_t)ol * s->fade) / NUWA_DSP_FADE);
            r = (int32_t)(((int64_t)r * (NUWA_DSP_FADE - s->fade) + (int64_t)orr * s->fade) / NUWA_DSP_FADE);
            --s->fade;
        }
        if (s->mode || s->fade) {
            int32_t peak = l < 0 ? -l : l;
            const int32_t ar = r < 0 ? -r : r;
            if (ar > peak) peak = ar;
            /* Stereo-linked peak ceiling -1 dBFS; immediate attack, ~100 ms release. */
            const int32_t ceiling = 29204 * 256;
            const uint32_t target = peak > ceiling ? (uint32_t)(((int64_t)ceiling * 65536) / peak) : 65536;
            if (target < s->limiter_q16) s->limiter_q16 = target;
            else if (s->limiter_q16 < 65536) s->limiter_q16 += (65536 - s->limiter_q16 + 4799) / 4800;
            if (s->limiter_q16 > target) s->limiter_q16 = target;
            l = (int32_t)(((int64_t)l * s->limiter_q16) / 65536);
            r = (int32_t)(((int64_t)r * s->limiter_q16) / 65536);
        }
        pcm[2 * i] = (int16_t)nuwa_dsp_clamp((l + (l >= 0 ? 128 : -128)) / 256, 32767);
        pcm[2 * i + 1] = (int16_t)nuwa_dsp_clamp((r + (r >= 0 ? 128 : -128)) / 256, 32767);
    }
    s->next_period = period + 1;
    s->valid = 1;
}
#endif
