/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "NuwaMicRoute.h"
#include "NuwaWcd938xMic.h"
#include "ShengAudioReach.h"
#include "ShengGpr.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }

static unsigned blocks(const uint8_t *pkt, uint32_t n, uint32_t *id, uint32_t *off, unsigned max)
{
    GprPacket p;
    CHECK(gpr_decode(pkt, n, &p) == GprOk && p.size == n);
    CHECK(p.payload_bytes >= 16 && le32(p.payload + 12) == p.payload_bytes - 16);
    unsigned count = 0;
    for (uint32_t at = 16; at < p.payload_bytes; ) {
        CHECK(at + 16 <= p.payload_bytes);
        const uint32_t size = le32(p.payload + at + 8);
        CHECK(size % 8 == 0 && at + 16 + size <= p.payload_bytes);
        CHECK(count < max);
        id[count] = le32(p.payload + at + 4);
        off[count] = 24 + at + 16;
        ++count;
        at += 16 + size;
    }
    return count;
}

static const NuwaWcdStep expected_amic1[] = {
    {NuwaWcdUpdate, 0x3f, 0x23, 0x3022, 0},
    {NuwaWcdUpdate, 0xf0, 0xf0, 0x3409, 0},
    {NuwaWcdUpdate, 0x10, 0x10, 0x3408, 0},
    {NuwaWcdUpdate, 0x01, 0x01, 0x3417, 0},
    {NuwaWcdUpdate, 0xc0, 0x40, 0x3022, 0},
    {NuwaWcdUpdate, 0x01, 0x01, 0x345a, 0},
    {NuwaWcdUpdate, 0x18, 0x18, 0x3408, 0},
    {NuwaWcdUpdate, 0x03, 0x02, 0x3457, 0},
    {NuwaWcdUpdate, 0x40, 0x40, 0x300f, 0},
    {NuwaWcdUpdate, 0x0f, 0x03, 0x3410, 0},
    {NuwaWcdUpdate, 0x10, 0x10, 0x3409, 0},
    {NuwaWcdUpdate, 0x40, 0x00, 0x300f, 0},
    {NuwaWcdUpdate, 0x1f, 16,   0x300e, 0},
};

static int has_step(const NuwaWcd938xMicPlan *p, uint16_t reg, uint8_t mask, uint8_t value)
{
    for (unsigned i = 0; i < p->count; ++i) {
        const NuwaWcdStep *s = &p->steps[i];
        if (s->op == NuwaWcdUpdate && s->reg == reg && s->mask == mask && s->value == value) return 1;
    }
    return 0;
}

static unsigned count_reg(const NuwaWcd938xMicPlan *p, uint16_t reg)
{
    unsigned n = 0;
    for (unsigned i = 0; i < p->count; ++i) if (p->steps[i].reg == reg) ++n;
    return n;
}

int main(void)
{
    CHECK(NUWA_MIC_MODE_DEFAULT == 0u && NUWA_MIC_MODE_AMIC1 == 0u && NUWA_MIC_MODE_AMIC5 == 1u && NUWA_MIC_MODE_DUAL == 2u);
    CHECK(nuwa_mic_mode_sanitize(0) == 0 && nuwa_mic_mode_sanitize(1) == 1 && nuwa_mic_mode_sanitize(2) == 2);
    CHECK(nuwa_mic_mode_sanitize(3) == 0 && nuwa_mic_mode_sanitize(0xffffffffu) == 0);
    CHECK(nuwa_mic_boot_mode(0, 2) == 0 && nuwa_mic_boot_mode(1, 2) == 2 && nuwa_mic_boot_mode(1, 9) == 0);

    CHECK(nuwa_mic_channels(0) == 1 && nuwa_mic_channels(1) == 1 && nuwa_mic_channels(2) == 2);
    CHECK(nuwa_mic_channel_mask(0) == 1u && nuwa_mic_channel_mask(1) == 1u && nuwa_mic_channel_mask(2) == 3u);
    const ArFormat m0 = nuwa_mic_format(0), m1 = nuwa_mic_format(1), m2 = nuwa_mic_format(2);
    CHECK(m0.rate == 48000 && m0.bits == 16 && m0.channels == 1);
    CHECK(m1.rate == 48000 && m1.bits == 16 && m1.channels == 1);
    CHECK(m2.rate == 48000 && m2.bits == 16 && m2.channels == 2);
    CHECK(nuwa_mic_period_bytes(0, 480) == 960 && nuwa_mic_period_bytes(1, 480) == 960 && nuwa_mic_period_bytes(2, 480) == 1920);
    CHECK(nuwa_mic_frames_from_bytes(960, 0) == 480 && nuwa_mic_frames_from_bytes(1920, 2) == 480);
    CHECK(nuwa_mic_align_offset(0, 1, 960) == 0 && nuwa_mic_align_offset(1, 1, 960) == 0);
    CHECK(nuwa_mic_align_offset(0, 2, 1920) == 0 && nuwa_mic_align_offset(2, 2, 1920) == 0);
    CHECK(nuwa_mic_align_offset(3, 2, 1920) == 0 && nuwa_mic_align_offset(6, 2, 1920) == 4);
    CHECK(nuwa_mic_align_offset(1920, 2, 1920) == 0 && nuwa_mic_align_offset(1921, 2, 1920) == 0);

    NuwaWcd938xMicPlan p0, p1, p2;
    CHECK(!nuwa_wcd938x_mic_plan(0, NULL));
    CHECK(nuwa_wcd938x_mic_plan(0, &p0));
    CHECK(p0.mode == 0 && p0.channels == 1 && p0.channel_mask == 1u);
    CHECK(p0.slave_channel_mask == 1 && p0.master_dp2_channel_mask == 1 && p0.decimator_enable_mask == 1);
    CHECK(p0.decimator0_source == 1 && p0.decimator1_source == 0 && p0.micbias_mask == 0x01);
    CHECK(p0.count == sizeof expected_amic1 / sizeof expected_amic1[0]);
    for (unsigned i = 0; i < p0.count; ++i) {
        CHECK(p0.steps[i].op == expected_amic1[i].op && p0.steps[i].reg == expected_amic1[i].reg &&
              p0.steps[i].mask == expected_amic1[i].mask && p0.steps[i].value == expected_amic1[i].value);
    }

    CHECK(nuwa_wcd938x_mic_plan(1, &p1));
    CHECK(p1.mode == 1 && p1.channels == 1 && p1.channel_mask == 1u);
    CHECK(p1.slave_channel_mask == 0x02 && p1.master_dp2_channel_mask == 0x02 && p1.decimator_enable_mask == 1);
    CHECK(p1.decimator0_source == 2 && p1.decimator1_source == 0 && p1.micbias_mask == 0x08);
    CHECK(has_step(&p1, 0x3026, 0x3f, 0x23) && has_step(&p1, 0x3026, 0xc0, 0x40));
    CHECK(has_step(&p1, 0x345a, 0x09, 0x08));
    CHECK(has_step(&p1, 0x3411, 0xf0, 0x30) && has_step(&p1, 0x3409, 0x80, 0x80));
    CHECK(has_step(&p1, 0x3011, 0x20, 0x20) && has_step(&p1, 0x3011, 0x20, 0x00));
    CHECK(has_step(&p1, 0x3011, 0x1f, 16));
    CHECK(count_reg(&p1, 0x3022) == 0 && count_reg(&p1, 0x300e) == 0 && count_reg(&p1, 0x3410) == 0);

    CHECK(nuwa_wcd938x_mic_plan(2, &p2));
    CHECK(p2.mode == 2 && p2.channels == 2 && p2.channel_mask == 3u);
    CHECK(p2.slave_channel_mask == 0x03 && p2.master_dp2_channel_mask == 0x03 && p2.decimator_enable_mask == 3);
    CHECK(p2.decimator0_source == 1 && p2.decimator1_source == 2 && p2.micbias_mask == 0x09);
    CHECK(has_step(&p2, 0x3022, 0x3f, 0x23) && has_step(&p2, 0x3022, 0xc0, 0x40));
    CHECK(has_step(&p2, 0x3026, 0x3f, 0x23) && has_step(&p2, 0x3026, 0xc0, 0x40));
    CHECK(has_step(&p2, 0x345a, 0x09, 0x09));
    CHECK(has_step(&p2, 0x3410, 0x0f, 0x03) && has_step(&p2, 0x3409, 0x10, 0x10) && has_step(&p2, 0x300e, 0x1f, 16));
    CHECK(has_step(&p2, 0x3411, 0xf0, 0x30) && has_step(&p2, 0x3409, 0x80, 0x80) && has_step(&p2, 0x3011, 0x1f, 16));

    for (unsigned mode = 0; mode < NUWA_MIC_MODE_COUNT; ++mode) {
        NuwaWcd938xMicPlan p;
        CHECK(nuwa_wcd938x_mic_plan(mode, &p) && p.count > 0 && p.count <= NUWA_WCD_MAX_STEPS);
        for (unsigned i = 0; i < p.count; ++i) {
            const NuwaWcdStep *s = &p.steps[i];
            CHECK(s->op == NuwaWcdUpdate && s->reg >= 0x3000 && s->mask != 0);
            CHECK((s->value & (uint8_t)~s->mask) == 0);
        }
    }
    CHECK(nuwa_wcd938x_mic_plan(99, &p0) && p0.mode == 0);

    /* AudioReach graph encoding for mono and opt-in stereo capture. */
    uint8_t b[GPR_MAX_PACKET];
    uint32_t id[8], off[8];
    GprPacket pk;
    uint32_t n = ar_config_mic_device(b, sizeof b, 1, 17, &m2, nuwa_mic_channel_mask(2));
    CHECK(n && n <= GPR_MAX_PACKET && gpr_decode(b, n, &pk) == GprOk && pk.opcode == AR_OP_SET_CFG);
    CHECK(blocks(b, n, id, off, 8) == 4);
    CHECK(id[0] == 0x08001017 && le32(b + off[0]) == 48000 && le16(b + off[0] + 4) == 16 && le16(b + off[0] + 6) == 2);
    CHECK(id[2] == 0x08001063 && le32(b + off[2]) == 1 && le32(b + off[2] + 4) == 4 && le32(b + off[2] + 8) == 3);
    n = ar_config_capture_stream(b, sizeof b, 1, 18, &m2);
    CHECK(n && n <= GPR_MAX_PACKET && blocks(b, n, id, off, 8) == 2);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(le32(b + off[i] - 8) == 32);
        CHECK(le16(b + off[i] + 12) == 16 && le16(b + off[i] + 18) == 15);
        CHECK(le16(b + off[i] + 26) == 2 && b[off[i] + 28] == 1 && b[off[i] + 29] == 2);
    }
    n = ar_config_mic_device(b, sizeof b, 1, 19, &m0, nuwa_mic_channel_mask(0));
    CHECK(n && gpr_decode(b, n, &pk) == GprOk && blocks(b, n, id, off, 8) == 4);
    CHECK(le16(b + off[0] + 6) == 1 && le32(b + off[2] + 8) == 1);

    /* Primary-channel copy for the mono HAL ring: identity for 1ch, channel 0 for 2ch. */
    const int16_t dual[8] = {100, -100, 200, -200, 300, -300, 400, -400};
    int16_t mono[4] = {0};
    const unsigned ch2 = nuwa_mic_channels(2);
    const uint32_t frames = nuwa_mic_frames_from_bytes(sizeof dual, 2);
    CHECK(frames == 4);
    for (uint32_t i = 0; i < frames; ++i) mono[i] = dual[i * ch2];
    CHECK(mono[0] == 100 && mono[1] == 200 && mono[2] == 300 && mono[3] == 400);
    int16_t one[4];
    const int16_t src1[4] = {1, 2, 3, 4};
    const unsigned ch1 = nuwa_mic_channels(0);
    const uint32_t frames1 = nuwa_mic_frames_from_bytes(sizeof src1, 0);
    for (uint32_t i = 0; i < frames1; ++i) one[i] = src1[i * ch1];
    CHECK(frames1 == 4 && one[0] == 1 && one[1] == 2 && one[2] == 3 && one[3] == 4);

    printf("PASS nuwa mic route: %u checks (mode0 production AMIC1 contract, AMIC5/dual scaffold, graph encoding)\n", checks);
    return 0;
}
