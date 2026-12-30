// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Host tests for the nuwa fixed-point 48 kHz speaker DSP (package/NuwaAudioDsp.h) and the dual
// CS35L41 EINT fault step-down policy/program (package/NuwaCs35l41.h, NuwaCs35l41.c).
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../NuwaAudioDsp.h"
#include "../NuwaCs35l41.h"

static double response(unsigned mode, double hz, int side, double amp) {
    NuwaAudioDsp s;
    nuwa_dsp_reset(&s);
    double sum = 0;
    for (unsigned p = 0; p < 200; ++p) {
        int16_t pcm[960];
        for (unsigned i = 0; i < 480; ++i) {
            const double x = amp * sin(6.283185307179586 * hz * (p * 480 + i) / 48000.0);
            const int16_t a = (int16_t)x;
            pcm[2 * i] = a;
            pcm[2 * i + 1] = side ? (int16_t)-a : a;
        }
        nuwa_dsp_process(&s, pcm, 480, p, mode, 1u << 24);
        if (p >= 100)
            for (unsigned i = 0; i < 480; ++i) sum += (double)pcm[2 * i] * (double)pcm[2 * i];
    }
    return 20.0 * log10(sqrt(sum / 48000.0) / (amp / sqrt(2.0)));
}

static void test_dsp(void) {
    NuwaAudioDsp s;
    nuwa_dsp_reset(&s);
    for (unsigned p = 0; p < 20; ++p) {
        int16_t pcm[960], orig[960];
        for (unsigned i = 0; i < 960; ++i) pcm[i] = orig[i] = (int16_t)((i * 7919u + p * 577u) % 65536u - 32768);
        nuwa_dsp_process(&s, pcm, 480, p, 0, 1u << 24);
        assert(memcmp(pcm, orig, sizeof pcm) == 0);
    }
    for (unsigned mode = 1; mode < NUWA_DSP_MODES; ++mode) {
        NuwaAudioDsp t;
        nuwa_dsp_reset(&t);
        for (unsigned p = 0; p < 60; ++p) {
            int16_t pcm[960];
            for (unsigned i = 0; i < 960; ++i) pcm[i] = (int16_t)((i * 7919u + p * 577u) % 65536u - 32768);
            nuwa_dsp_process(&t, pcm, 480, p, mode, 1u << 24);
            for (unsigned i = 0; i < 960; ++i) assert(pcm[i] >= -32768 && pcm[i] <= 32767);
        }
        for (unsigned p = 60; p < 65; ++p) {
            int16_t z[960] = {0};
            nuwa_dsp_process(&t, z, 480, p, 0, 1u << 24);
            /* p == 60 is the 480-frame crossfade out of the old mode; after it bypass is exact. */
            if (p > 60)
                for (unsigned i = 0; i < 960; ++i) assert(z[i] == 0);
        }
        int16_t exact[960], orig[960];
        for (unsigned i = 0; i < 960; ++i) exact[i] = orig[i] = (int16_t)((i * 3571u + 17u) % 65536u - 32768);
        nuwa_dsp_process(&t, exact, 480, 65, 0, 1u << 24);
        assert(memcmp(exact, orig, sizeof exact) == 0);
    }

    const double low = response(1, 30, 0, 3000), hpf = response(1, 95, 0, 3000);
    const double mid = response(1, 1000, 0, 3000), presence = response(1, 3500, 0, 3000);
    assert(low < -15.0 && low > -24.0);
    assert(hpf > -4.5 && hpf < -2.0);
    assert(mid > -0.8 && mid < 0.2);
    assert(presence > -2.5 && presence < -0.8);
    assert(response(2, 30, 0, 3000) < -15.0);
    assert(response(3, 30, 0, 3000) < -15.0);

    const double mono = response(3, 1000, 0, 3000), side = response(3, 1000, 1, 3000);
    assert(side - mono > 1.3 && side - mono < 1.7);

    assert(nuwa_dsp_compressor_gain(8192, 8192) == 65536);
    assert(nuwa_dsp_compressor_gain(16384, 8192) == 46341);
    assert(nuwa_dsp_compressor_gain(32768, 8192) == 32768);
    assert(nuwa_dsp_compressor_gain(65536, 8192) == 23170);
    {
        NuwaAudioDsp linked;
        nuwa_dsp_reset(&linked);
        for (unsigned p = 0; p < 500; ++p) {
            int16_t pcm[960];
            for (unsigned i = 0; i < 480; ++i) pcm[2 * i] = pcm[2 * i + 1] = p < 50 ? 20000 : 0;
            nuwa_dsp_process(&linked, pcm, 480, p, 1, 1u << 24);
            for (unsigned i = 0; i < 480; ++i) {
                assert(pcm[2 * i] == pcm[2 * i + 1]);
                if (p > 490) assert(pcm[2 * i] == 0);
            }
        }
        assert(linked.active.gain[0] > 65000 && linked.active.gain[1] > 65000);
    }

    {
        NuwaAudioDsp lim;
        nuwa_dsp_reset(&lim);
        int32_t peak = 0;
        for (unsigned p = 0; p < 100; ++p) {
            int16_t pcm[960];
            for (unsigned i = 0; i < 480; ++i) {
                const int16_t a = (int16_t)((i & 1) ? 32767 : -32768);
                pcm[2 * i] = pcm[2 * i + 1] = a;
            }
            nuwa_dsp_process(&lim, pcm, 480, p, 1, 1u << 24);
            if (p > 20)
                for (unsigned i = 0; i < 960; ++i) {
                    const int32_t v = pcm[i] < 0 ? -pcm[i] : pcm[i];
                    if (v > peak) peak = v;
                }
        }
        assert(peak <= 29205 && peak > 20000);
    }

    {
        NuwaAudioDsp lim;
        nuwa_dsp_reset(&lim);
        int32_t peak = 0;
        uint32_t min_limiter = 65536;
        for (unsigned p = 0; p < 20; ++p) {
            int16_t pcm[960];
            memset(pcm, 0, sizeof pcm);
            if (p == 5) { pcm[0] = 32767; pcm[1] = 32767; }
            nuwa_dsp_process(&lim, pcm, 480, p, 1, 1u << 24);
            if (lim.limiter_q16 < min_limiter) min_limiter = lim.limiter_q16;
            for (unsigned i = 0; i < 960; ++i) {
                const int32_t v = pcm[i] < 0 ? -pcm[i] : pcm[i];
                if (v > peak) peak = v;
            }
        }
        assert(peak == 29204 && min_limiter < 65536);
        assert(lim.limiter_q16 > min_limiter);   /* ~100 ms release recovers */
    }

    nuwa_dsp_process(NULL, NULL, 0, 0, 1, 1u << 24);
    nuwa_dsp_reset(NULL);
    assert(nuwa_dsp_compressor_gain(100, 0) == 65536);
}

static uint32_t be32(const uint8_t *b) {
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

static int apply_gain_program(unsigned gain_db, uint32_t initial, uint32_t *final) {
    Cs35Step steps[CS35_MAX_STEPS];
    const unsigned n = cs35_gain_program(steps, gain_db);
    if (!n) return 0;
    static uint32_t regs[CS35_AMP_GAIN / 4 + 1];
    memset(regs, 0, sizeof regs);
    regs[CS35_AMP_GAIN / 4] = initial;
    Cs35Run r;
    Cs35Action a;
    cs35_run_start(&r, steps, n);
    for (unsigned guard = 0; guard < 20; ++guard) {
        const int k = cs35_run_next(&r, &a);
        if (k == Cs35Finished) break;
        if (k == Cs35Wait) continue;
        assert(k == Cs35Transfer);
        const uint32_t reg = be32(a.bytes);
        if (a.read_length) {
            assert(reg == CS35_AMP_GAIN && a.length == 4 && a.read_length == 4);
            cs35_run_result(&r, regs[reg / 4]);
        } else {
            assert(reg == CS35_AMP_GAIN && a.length == 8);
            regs[reg / 4] = be32(a.bytes + 4);
            cs35_run_result(&r, 0);
        }
    }
    *final = regs[CS35_AMP_GAIN / 4];
    return 1;
}

static void test_gain_program(void) {
    Cs35Step steps[CS35_MAX_STEPS];
    const unsigned n = cs35_gain_program(steps, 14);
    assert(n == 1 && steps[0].op == Cs35Update && steps[0].reg == CS35_AMP_GAIN &&
           steps[0].mask == 0x3e0u && steps[0].value == (14u << 5));
    assert(cs35_gain_program(steps, 0) == 1 && steps[0].value == 0);
    assert(cs35_gain_program(steps, 20) == 1 && steps[0].value == (20u << 5));
    assert(cs35_gain_program(steps, 21) == 0);
    assert(cs35_gain_program(NULL, 14) == 0);
    uint32_t final = 0;
    assert(apply_gain_program(14, 0x2033u, &final));
    assert(final == ((0x2033u & ~0x3e0u) | (14u << 5)));
    assert(apply_gain_program(8, 0x2033u, &final) && final == ((0x2033u & ~0x3e0u) | (8u << 5)));
}

static void test_fault_policy(void) {
    NuwaAmpFaultState s;
    nuwa_amp_fault_init(&s);
    assert(s.gainDb == 18u && s.steps == 0 && s.cleanPolls == 0);
    assert(nuwa_amp_fault_update(&s, 0) == NuwaAmpFaultNone && s.gainDb == 18u);

    const uint32_t hard[] = {0x80000000u, 0x00020000u, 0x00000100u, 0x00000080u, 0x00000040u};
    for (unsigned i = 0; i < sizeof hard / sizeof *hard; ++i) {
        NuwaAmpFaultState h;
        nuwa_amp_fault_init(&h);
        assert(nuwa_amp_fault_update(&h, hard[i]) == NuwaAmpFaultStop);
        nuwa_amp_fault_init(&h);
        assert(nuwa_amp_fault_update(&h, hard[i] | NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStop);
    }

    nuwa_amp_fault_init(&s);
    const unsigned expected[] = {16, 14, 12, 10, 8};
    for (unsigned i = 0; i < 5; ++i) {
        assert(nuwa_amp_fault_update(&s, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStepDown);
        assert(s.gainDb == expected[i] && s.steps == i + 1);
    }
    assert(nuwa_amp_fault_update(&s, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStop);

    nuwa_amp_fault_init(&s);
    assert(nuwa_amp_fault_update(&s, NUWA_CS35L41_EINT1_TEMP_WARN) == NuwaAmpFaultStepDown && s.gainDb == 16);
    for (unsigned i = 0; i < 7; ++i)
        assert(nuwa_amp_fault_update(&s, 0) == NuwaAmpFaultNone && s.gainDb == 16);
    assert(nuwa_amp_fault_update(&s, 0) == NuwaAmpFaultRecover && s.gainDb == 18 && s.steps == 0 && s.cleanPolls == 0);
    for (unsigned i = 0; i < 16; ++i) assert(nuwa_amp_fault_update(&s, 0) == NuwaAmpFaultNone);
    assert(s.gainDb == 18 && s.steps == 0);

    assert(nuwa_amp_fault_update(NULL, 0) == NuwaAmpFaultNone);
}

int main(void) {
    test_dsp();
    test_gain_program();
    test_fault_policy();
    printf("PASS audiodsp/fault: Q30 48 kHz 95 Hz HPF + voicing EQ + limiter, gain program and EINT fault step-down\n");
    return 0;
}
