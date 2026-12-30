/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Copyright (c) 2026 pubglite55 */
/* Host ASan+UBSan unit test for camera/NuwaCameraPattern.h,
 * camera/NuwaCameraTiming.h and camera/NuwaCameraLive.h (Phase 2A mock test
 * pattern engine, scaler/mirror, pixel formats/strides/odd dimensions, Bayer
 * raw caps, timing/metadata, live RAW10 conversion and 4-sensor mapping). */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "NuwaCameraPattern.h"
#include "NuwaCameraTiming.h"
#include "NuwaCameraLive.h"

static int g_checks = 0;

#define CHECK(cond) do { \
    assert(cond); \
    g_checks++; \
} while (0)

static int absdiff_int(int a, int b) { return (a > b) ? (a - b) : (b - a); }

static double absdiff_double(double a, double b) { return (a > b) ? (a - b) : (b - a); }

static uint32_t bgra_pixel(const uint8_t *base, size_t stride, uint32_t x, uint32_t y) {
    return *(const uint32_t *)(base + (size_t)y * stride + (size_t)x * 4u);
}

static NuwaPatternConfig make_cfg(uint32_t w, uint32_t h, int is_front, uint64_t frame_num) {
    NuwaPatternConfig c;
    memset(&c, 0, sizeof(c));
    c.width = w;
    c.height = h;
    c.src_width = 4224u;
    c.src_height = 3024u;
    c.zoom = 1.0;
    c.scale_factor = 1.0;
    c.crop_x = 0.0;
    c.crop_y = 0.0;
    c.crop_w = 1.0;
    c.crop_h = 1.0;
    c.is_front = is_front;
    c.role = is_front ? NUWA_LENS_FRONT : NUWA_LENS_BACK_WIDE;
    c.prefer_709 = 0;
    c.frame_num = frame_num;
    return c;
}

/* Expected RGB -> YCbCr using double-precision reference formulas. */
static void ref_ycc(double r, double g, double b, int prefer_709, int full_range,
                    int *y_out, int *cb_out, int *cr_out) {
    double yf, cb0, cr0;
    if (prefer_709) {
        yf = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        cb0 = -0.114572 * r - 0.385428 * g + 0.5 * b;
        cr0 = 0.5 * r - 0.454153 * g - 0.045847 * b;
    } else {
        yf = 0.299 * r + 0.587 * g + 0.114 * b;
        cb0 = -0.168736 * r - 0.331264 * g + 0.5 * b;
        cr0 = 0.5 * r - 0.418688 * g - 0.081312 * b;
    }
    if (full_range) {
        *y_out = (int)(yf + 0.5);
        *cb_out = (int)(cb0 + 128.0 + 0.5);
        *cr_out = (int)(cr0 + 128.0 + 0.5);
    } else {
        *y_out = 16 + (int)(yf * 219.0 / 255.0 + 0.5);
        *cb_out = 128 + (int)(cb0 * 224.0 / 255.0 + (cb0 >= 0.0 ? 0.5 : -0.5));
        *cr_out = 128 + (int)(cr0 * 224.0 / 255.0 + (cr0 >= 0.0 ? 0.5 : -0.5));
    }
}

static void test_pattern_eval_and_bars(void) {
    NuwaPatternConfig cfg = make_cfg(64, 48, 0, 0);
    static const uint8_t bars[7][3] = {
        { 191, 191, 191 }, { 191, 191, 0 }, { 0, 191, 191 }, { 0, 191, 0 },
        { 191, 0, 191 }, { 191, 0, 0 }, { 0, 0, 191 },
    };
    for (int i = 0; i < 7; ++i) {
        uint8_t r = 0, g = 0, b = 0;
        nuwa_pattern_eval_rgb(&cfg, ((double)i + 0.5) / 7.0, 0.30, &r, &g, &b);
        CHECK(r == bars[i][0] && g == bars[i][1] && b == bars[i][2]);
    }

    /* Grayscale ramp increases left -> right (sample away from the moving marker). */
    uint8_t r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0;
    nuwa_pattern_eval_rgb(&cfg, 0.20, 0.64, &r0, &g0, &b0);
    nuwa_pattern_eval_rgb(&cfg, 0.60, 0.64, &r1, &g1, &b1);
    CHECK(r0 == g0 && g0 == b0 && r1 == g1 && g1 == b1);
    CHECK(r1 > r0);
    CHECK(r0 == (uint8_t)(0.20 * 255.0));
    CHECK(r1 == (uint8_t)(0.60 * 255.0));

    /* Outside canvas returns the neutral dark border. */
    uint8_t ro = 0, go = 0, bo = 0;
    nuwa_pattern_eval_rgb(&cfg, -0.1, 0.5, &ro, &go, &bo);
    CHECK(ro == 24 && go == 24 && bo == 28);
    nuwa_pattern_eval_rgb(&cfg, 1.5, 0.5, &ro, &go, &bo);
    CHECK(ro == 24 && go == 24 && bo == 28);
}

static void test_bgra_pattern_render(void) {
    const uint32_t w = 252, h = 140;
    const size_t stride = (size_t)w * 4u + 16u;
    uint8_t *buf = (uint8_t *)malloc(stride * h);
    CHECK(buf != NULL);
    memset(buf, 0x5A, stride * h);
    NuwaPatternConfig cfg = make_cfg(w, h, 0, 5);
    cfg.src_width = w;
    cfg.src_height = h;
    cfg.role = NUWA_LENS_FRONT;
    cfg.frame_num = 5;
    nuwa_pattern_render_bgra(buf, stride, &cfg);

    /* Checkerboard + slant band produces both dark and bright pixels. */
    int dark = 0, bright = 0;
    for (uint32_t y = (uint32_t)(0.68 * h); y < (uint32_t)(0.78 * h); ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t px = bgra_pixel(buf, stride, x, y);
            const uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
            if (r == 16u) dark++;
            if (r == 235u) bright++;
        }
    }
    CHECK(dark > 100 && bright > 100);

    /* Row padding untouched. */
    for (uint32_t y = 0; y < h; ++y) {
        for (size_t b = (size_t)w * 4u; b < stride; ++b) {
            CHECK(buf[(size_t)y * stride + b] == 0x5Au);
        }
    }

    /* Decode the 24-bit block code from the bottom band. */
    uint32_t decoded = 0;
    for (int cell = 0; cell < 24; ++cell) {
        const double uc = 0.02 + ((double)cell + 0.5) * (0.96 / 24.0);
        const double vc = 0.88;
        const uint32_t x = (uint32_t)(uc * (double)w);
        const uint32_t y = (uint32_t)(vc * (double)h);
        const uint32_t px = bgra_pixel(buf, stride, x, y);
        const uint8_t r = (uint8_t)((px >> 16) & 0xFFu);
        CHECK(r == 50u || r == 235u);
        decoded = (decoded << 1) | (r == 235u ? 1u : 0u);
    }
    uint32_t expect_bits = 5u | ((uint32_t)NUWA_LENS_FRONT << 20) | (((5u & 1u)) << 23);
    CHECK(decoded == expect_bits);

    /* Moving marker changes position with frame_num. */
    NuwaPatternConfig cfg0 = make_cfg(w, h, 0, 0);
    NuwaPatternConfig cfg15 = make_cfg(w, h, 0, 15);
    cfg0.src_width = w;
    cfg0.src_height = h;
    cfg15.src_width = w;
    cfg15.src_height = h;
    nuwa_pattern_render_bgra(buf, stride, &cfg0);
    const uint32_t yrow = (uint32_t)(0.64 * (double)h);
    int pos0 = -1, pos15 = -1;
    for (uint32_t x = 0; x < (uint32_t)(0.7 * (double)w); ++x) {
        const uint32_t px = bgra_pixel(buf, stride, x, yrow);
        if (px == 0xFFFFFFFFu && pos0 < 0) pos0 = (int)x;
    }
    nuwa_pattern_render_bgra(buf, stride, &cfg15);
    for (uint32_t x = 0; x < (uint32_t)(0.7 * (double)w); ++x) {
        const uint32_t px = bgra_pixel(buf, stride, x, yrow);
        if (px == 0xFFFFFFFFu && pos15 < 0) pos15 = (int)x;
    }
    CHECK(pos0 >= 0 && pos15 >= 0 && pos15 > pos0 + 20);

    /* Guard: too-small stride leaves memory untouched. */
    uint8_t guard[64];
    memset(guard, 0x44, sizeof(guard));
    nuwa_pattern_render_bgra(guard, 4, &cfg);
    for (size_t i = 0; i < sizeof(guard); ++i) CHECK(guard[i] == 0x44u);
    free(buf);
}

static void test_nv12_8_and_10(void) {
    const uint32_t w = 140, h = 80;
    const size_t ys = (size_t)w + 23u;
    const size_t uvs = (size_t)w + 23u;
    uint8_t *y = (uint8_t *)calloc((size_t)h, ys);
    uint8_t *uv = (uint8_t *)calloc((size_t)h, uvs);
    CHECK(y && uv);

    /* 420f full-range BT.601 bars. */
    memset(y, 0x5A, (size_t)h * ys);
    memset(uv, 0x5A, (size_t)h * uvs);
    NuwaPatternConfig cfg = make_cfg(w, h, 0, 0);
    cfg.prefer_709 = 0;
    nuwa_pattern_render_nv12_8(y, ys, uv, uvs, NUWA_PIXFMT_420F, &cfg);
    for (int bar = 0; bar < 7; ++bar) {
        const double u = ((double)bar + 0.5) / 7.0;
        const uint32_t x = (uint32_t)(u * (double)w) & ~1u;
        const uint32_t row = (uint32_t)(0.30 * (double)h);
        uint8_t r, g, b;
        nuwa_pattern_eval_rgb(&cfg, u, (double)row / (double)h, &r, &g, &b);
        int ey, ecb, ecr;
        ref_ycc(r, g, b, 0, 1, &ey, &ecb, &ecr);
        CHECK(absdiff_int(y[(size_t)row * ys + x], ey) <= 4);
        CHECK(absdiff_int(uv[(size_t)(row / 2u) * uvs + x], ecb) <= 5);
        CHECK(absdiff_int(uv[(size_t)(row / 2u) * uvs + x + 1u], ecr) <= 5);
    }
    /* Padding untouched. */
    for (uint32_t row = 0; row < h; ++row) {
        for (size_t c = w; c < ys; ++c) CHECK(y[(size_t)row * ys + c] == 0x5Au);
        if (row < (h + 1u) / 2u) {
            for (size_t c = w; c < uvs; ++c) CHECK(uv[(size_t)row * uvs + c] == 0x5Au);
        }
    }

    /* 420v video-range BT.709 bars. */
    memset(y, 0x5A, (size_t)h * ys);
    memset(uv, 0x5A, (size_t)h * uvs);
    cfg.prefer_709 = 1;
    nuwa_pattern_render_nv12_8(y, ys, uv, uvs, NUWA_PIXFMT_420V, &cfg);
    for (int bar = 0; bar < 7; ++bar) {
        const double u = ((double)bar + 0.5) / 7.0;
        const uint32_t x = (uint32_t)(u * (double)w) & ~1u;
        const uint32_t row = (uint32_t)(0.30 * (double)h);
        uint8_t r, g, b;
        nuwa_pattern_eval_rgb(&cfg, u, (double)row / (double)h, &r, &g, &b);
        int ey, ecb, ecr;
        ref_ycc(r, g, b, 1, 0, &ey, &ecb, &ecr);
        CHECK(absdiff_int(y[(size_t)row * ys + x], ey) <= 4);
        CHECK(absdiff_int(uv[(size_t)(row / 2u) * uvs + x], ecb) <= 5);
        CHECK(absdiff_int(uv[(size_t)(row / 2u) * uvs + x + 1u], ecr) <= 5);
    }

    /* 10-bit biplanar formats: MSB alignment (low 6 bits zero), neutral gray chroma. */
    const size_t ys16 = (size_t)w * 2u + 32u;
    const size_t uvs16 = (size_t)((w + 1u) & ~1u) * 2u + 32u;
    uint8_t *y16 = (uint8_t *)calloc((size_t)h, ys16);
    uint8_t *uv16 = (uint8_t *)calloc((size_t)h, uvs16);
    CHECK(y16 && uv16);
    const uint32_t pix10[3] = { NUWA_PIXFMT_X420, NUWA_PIXFMT_XF20, NUWA_PIXFMT_X422 };
    for (size_t pi = 0; pi < 3; ++pi) {
        const uint32_t fmt = pix10[pi];
        const int full_range = (fmt == NUWA_PIXFMT_XF20) ? 1 : 0;
        memset(y16, 0x5A, (size_t)h * ys16);
        memset(uv16, 0x5A, (size_t)h * uvs16);
        cfg.prefer_709 = 0;
        nuwa_pattern_render_nv12_10(y16, ys16, uv16, uvs16, fmt, &cfg);
        const uint32_t uv_h = (fmt == NUWA_PIXFMT_X422) ? h : ((h + 1u) / 2u);
        const uint32_t row = (uint32_t)(0.30 * (double)h);
        for (uint32_t rrow = 0; rrow < h; ++rrow) {
            const uint16_t *rowp = (const uint16_t *)(y16 + (size_t)rrow * ys16);
            for (uint32_t c = 0; c < w; ++c) CHECK((rowp[c] & 0x003Fu) == 0u);
            for (size_t b = (size_t)w * 2u; b < ys16; ++b) {
                CHECK(y16[(size_t)rrow * ys16 + b] == 0x5Au);
            }
        }
        for (uint32_t rrow = 0; rrow < uv_h; ++rrow) {
            const uint16_t *rowp = (const uint16_t *)(uv16 + (size_t)rrow * uvs16);
            for (uint32_t c = 0; c < ((w + 1u) & ~1u); ++c) CHECK((rowp[c] & 0x003Fu) == 0u);
            for (size_t b = (size_t)((w + 1u) & ~1u) * 2u; b < uvs16; ++b) {
                CHECK(uv16[(size_t)rrow * uvs16 + b] == 0x5Au);
            }
        }
        /* Gray bar (191,191,191): neutral chroma exactly 0x8000. */
        const double u = 0.5 / 7.0;
        const uint32_t x = (uint32_t)(u * (double)w) & ~1u;
        const uint16_t *yp = (const uint16_t *)(y16 + (size_t)row * ys16);
        const uint16_t *uvp = (const uint16_t *)(uv16 + (size_t)((fmt == NUWA_PIXFMT_X422) ? row : (row / 2u)) * uvs16);
        int yf, cbf, crf;
        nuwa_pattern_rgb_to_ycc_full(191, 191, 191, 0, &yf, &cbf, &crf);
        const uint16_t exp_y = nuwa_pattern_y_10_msb(yf, full_range);
        CHECK(absdiff_int((int)yp[x], (int)exp_y) <= 64);
        CHECK(uvp[x] == 0x8000u && uvp[x + 1u] == 0x8000u);
    }
    /* x422 has one chroma row per luma row; check row parity data present. */
    cfg.prefer_709 = 0;
    nuwa_pattern_render_nv12_10(y16, ys16, uv16, uvs16, NUWA_PIXFMT_X422, &cfg);
    for (uint32_t rrow = 0; rrow < h; rrow += 2u) {
        const uint16_t *r0 = (const uint16_t *)(uv16 + (size_t)rrow * uvs16);
        const uint16_t *r1 = (const uint16_t *)(uv16 + (size_t)(rrow + 1u) * uvs16);
        CHECK(r0[0] != 0x5A5Au && r1[0] != 0x5A5Au);
    }

    /* Too-small strides leave guard buffers untouched. */
    uint8_t guard[128];
    memset(guard, 0x77, sizeof(guard));
    nuwa_pattern_render_nv12_8(guard, w - 1u, guard, w - 1u, NUWA_PIXFMT_420F, &cfg);
    nuwa_pattern_render_nv12_10(guard, w - 1u, guard, w - 1u, NUWA_PIXFMT_X420, &cfg);
    for (size_t i = 0; i < sizeof(guard); ++i) CHECK(guard[i] == 0x77u);

    free(y);
    free(uv);
    free(y16);
    free(uv16);
}

static void test_luma_formats(void) {
    const uint32_t w = 101, h = 57;
    const size_t s8 = (size_t)w + 11u;
    uint8_t *l8 = (uint8_t *)malloc(s8 * h);
    CHECK(l8 != NULL);
    memset(l8, 0x5A, s8 * h);
    NuwaPatternConfig cfg = make_cfg(w, h, 0, 7);
    nuwa_pattern_render_luma8(l8, s8, &cfg);
    const uint32_t row = (uint32_t)(0.64 * (double)h);
    CHECK(l8[(size_t)row * s8 + (uint32_t)(0.20 * (double)w)] <
          l8[(size_t)row * s8 + (uint32_t)(0.60 * (double)w)]);
    for (uint32_t r = 0; r < h; ++r) {
        for (size_t c = w; c < s8; ++c) CHECK(l8[(size_t)r * s8 + c] == 0x5Au);
    }

    const size_t s16 = (size_t)w * 2u + 16u;
    uint8_t *l16 = (uint8_t *)malloc(s16 * h);
    CHECK(l16 != NULL);
    memset(l16, 0x5A, s16 * h);
    nuwa_pattern_render_luma16(l16, s16, &cfg);
    for (uint32_t r = 0; r < h; ++r) {
        const uint16_t *rp = (const uint16_t *)(l16 + (size_t)r * s16);
        for (uint32_t c = 0; c < w; ++c) CHECK((rp[c] & 0x003Fu) == 0u);
        for (size_t b = (size_t)w * 2u; b < s16; ++b) CHECK(l16[(size_t)r * s16 + b] == 0x5Au);
    }
    const uint16_t *rp = (const uint16_t *)(l16 + (size_t)row * s16);
    CHECK(rp[(uint32_t)(0.20 * (double)w)] < rp[(uint32_t)(0.60 * (double)w)]);

    uint8_t guard[64];
    memset(guard, 0x66, sizeof(guard));
    nuwa_pattern_render_luma8(guard, w - 1u, &cfg);
    nuwa_pattern_render_luma16(guard, w - 1u, &cfg);
    for (size_t i = 0; i < sizeof(guard); ++i) CHECK(guard[i] == 0x66u);
    free(l8);
    free(l16);
}

static void test_scaler_zoom_crop_mirror(void) {
    NuwaPatternConfig cfg = make_cfg(64, 48, 0, 0);
    cfg.src_width = 64u;
    cfg.src_height = 48u;
    double su = 0.0, sv = 0.0;

    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su, &sv);
    CHECK(absdiff_double(su, 0.0) < 1e-12 && absdiff_double(sv, 0.0) < 1e-12);
    nuwa_pattern_map_uv(&cfg, 1.0, 1.0, &su, &sv);
    CHECK(absdiff_double(su, 1.0) < 1e-12 && absdiff_double(sv, 1.0) < 1e-12);

    cfg.zoom = 2.0;
    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su, &sv);
    CHECK(absdiff_double(su, 0.25) < 1e-12 && absdiff_double(sv, 0.25) < 1e-12);
    nuwa_pattern_map_uv(&cfg, 1.0, 1.0, &su, &sv);
    CHECK(absdiff_double(su, 0.75) < 1e-12 && absdiff_double(sv, 0.75) < 1e-12);

    cfg.zoom = 0.5;
    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su, &sv);
    CHECK(absdiff_double(su, -0.5) < 1e-12 && absdiff_double(sv, -0.5) < 1e-12);

    cfg.zoom = 1.0;
    cfg.scale_factor = 2.0;
    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su, &sv);
    CHECK(absdiff_double(su, 0.25) < 1e-12);

    cfg.scale_factor = 1.0;
    cfg.crop_x = 0.25;
    cfg.crop_y = 0.25;
    cfg.crop_w = 0.5;
    cfg.crop_h = 0.5;
    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su, &sv);
    CHECK(absdiff_double(su, 0.25) < 1e-12 && absdiff_double(sv, 0.25) < 1e-12);
    nuwa_pattern_map_uv(&cfg, 1.0, 1.0, &su, &sv);
    CHECK(absdiff_double(su, 0.75) < 1e-12 && absdiff_double(sv, 0.75) < 1e-12);
    nuwa_pattern_map_uv(&cfg, 0.5, 0.5, &su, &sv);
    CHECK(absdiff_double(su, 0.5) < 1e-12 && absdiff_double(sv, 0.5) < 1e-12);

    cfg.is_front = 1;
    double su_f = 0.0, sv_f = 0.0;
    nuwa_pattern_map_uv(&cfg, 0.0, 0.0, &su_f, &sv_f);
    CHECK(absdiff_double(su_f, 0.75) < 1e-12 && absdiff_double(sv_f, 0.25) < 1e-12);
    nuwa_pattern_map_uv(&cfg, 1.0, 1.0, &su_f, &sv_f);
    CHECK(absdiff_double(su_f, 0.25) < 1e-12 && absdiff_double(sv_f, 0.75) < 1e-12);

    /* Aspect-cover fit: 16:9 destination from 4:3 sensor canvas must not stretch. */
    NuwaPatternConfig acfg = make_cfg(160, 90, 0, 0);
    NuwaPatternMap amap;
    nuwa_pattern_make_map(&acfg, &amap);
    const double src_aspect =
        ((amap.x1 - amap.x0) * (double)acfg.src_width) /
        ((amap.y1 - amap.y0) * (double)acfg.src_height);
    CHECK(absdiff_double(src_aspect, 160.0 / 90.0) < 1e-9);
    CHECK(amap.y0 > 0.0 && amap.y1 < 1.0);
    CHECK(absdiff_double((amap.y0 + amap.y1) * 0.5, 0.5) < 1e-12);

    /* Front render must be an exact horizontal mirror of Back render. */
    const uint32_t w = 64, h = 48;
    const size_t stride = (size_t)w * 4u;
    uint8_t *back = (uint8_t *)malloc(stride * h);
    uint8_t *front = (uint8_t *)malloc(stride * h);
    CHECK(back && front);
    NuwaPatternConfig bcfg = make_cfg(w, h, 0, 11);
    NuwaPatternConfig fcfg = make_cfg(w, h, 1, 11);
    bcfg.src_width = w;
    bcfg.src_height = h;
    fcfg.src_width = w;
    fcfg.src_height = h;
    /* Same role bits in the block code so only mirroring differs. */
    fcfg.role = bcfg.role;
    nuwa_pattern_render_bgra(back, stride, &bcfg);
    nuwa_pattern_render_bgra(front, stride, &fcfg);
    for (uint32_t yy = 0; yy < h; ++yy) {
        for (uint32_t xx = 0; xx < w; ++xx) {
            CHECK(bgra_pixel(front, stride, xx, yy) == bgra_pixel(back, stride, w - 1u - xx, yy));
        }
    }

    /* Zoom 2x: left edge samples the yellow bar (0.25), not the gray bar (0.0). */
    NuwaPatternConfig zcfg = make_cfg(w, h, 0, 0);
    zcfg.src_width = 4224u;
    zcfg.src_height = 3024u;
    zcfg.zoom = 2.0;
    nuwa_pattern_render_bgra(back, stride, &zcfg);
    const uint32_t yrow = (uint32_t)(0.30 * (double)h);
    CHECK(bgra_pixel(back, stride, 0, yrow) == 0xFFBFBF00u); /* B=191,G=191,R=0 -> 0xFF00BFBF */

    /* FinalCropRect right half: left edge samples the green bar. */
    NuwaPatternConfig ccfg = make_cfg(w, h, 0, 0);
    ccfg.crop_x = 0.5;
    ccfg.crop_w = 0.5;
    nuwa_pattern_render_bgra(back, stride, &ccfg);
    CHECK(bgra_pixel(back, stride, 0, yrow) == 0xFF00BF00u); /* green B=0,G=191,R=0 */

    /* Zoom 0.5 reveals dark border at the corner while center stays green. */
    NuwaPatternConfig wcfg = make_cfg(w, h, 0, 0);
    wcfg.zoom = 0.5;
    nuwa_pattern_render_bgra(back, stride, &wcfg);
    CHECK(bgra_pixel(back, stride, 0, 0) == 0xFF18181Cu); /* border RGB(24,24,28) */
    CHECK(bgra_pixel(back, stride, w / 2u, (uint32_t)(0.30 * (double)h)) == 0xFF00BF00u);

    /* Non-integer scale/odd dimensions stay in-bounds and center maps to crop center. */
    const uint32_t ow = 101, oh = 57;
    const size_t ostride = (size_t)ow * 4u + 12u;
    uint8_t *obuf = (uint8_t *)malloc(ostride * oh);
    CHECK(obuf != NULL);
    memset(obuf, 0x5A, ostride * oh);
    NuwaPatternConfig ocfg = make_cfg(ow, oh, 0, 3);
    ocfg.zoom = 1.3;
    ocfg.crop_x = 0.1;
    ocfg.crop_y = 0.1;
    ocfg.crop_w = 0.8;
    ocfg.crop_h = 0.8;
    nuwa_pattern_render_bgra(obuf, ostride, &ocfg);
    nuwa_pattern_map_to_src(&ocfg, ow / 2u, oh / 2u, &su, &sv);
    CHECK(absdiff_double(su, 0.5) < 0.01 && absdiff_double(sv, 0.5) < 0.01);
    for (uint32_t yy = 0; yy < oh; ++yy) {
        for (size_t b = (size_t)ow * 4u; b < ostride; ++b) {
            CHECK(obuf[(size_t)yy * ostride + b] == 0x5Au);
        }
    }

    free(back);
    free(front);
    free(obuf);
}

static void test_raw_caps(void) {
    /* 70x20 with 70x20 canvas: bars are 10px wide, y=2..3 is in the bar band. */
    const uint32_t w = 70, h = 20;
    NuwaPatternConfig cfg = make_cfg(w, h, 0, 0);
    cfg.src_width = w;
    cfg.src_height = h;
    const uint32_t yellow14 = (191u * 16383u + 127u) / 255u;

    /* 14-bit Bayer phase checks at x=12,13 / y=2,3 inside the 75% yellow bar. */
    struct { uint32_t fmt; int ch00, ch10, ch01, ch11; } bayer14[] = {
        { NUWA_PIXFMT_BGG4, 2, 1, 1, 0 }, /* BGGR: B G / G R */
        { NUWA_PIXFMT_RGG4, 0, 1, 1, 2 }, /* RGGB: R G / G B */
        { NUWA_PIXFMT_GRB4, 1, 0, 2, 1 }, /* GRBG: G R / B G */
        { NUWA_PIXFMT_GBR4, 1, 2, 0, 1 }, /* GBRG: G B / R G */
    };
    const uint8_t yellow_rgb[3] = { 191, 191, 0 }; /* R, G, B */
    for (size_t i = 0; i < sizeof(bayer14) / sizeof(bayer14[0]); ++i) {
        const size_t row_bytes = nuwa_pattern_raw_row_bytes(bayer14[i].fmt, w);
        CHECK(row_bytes == (size_t)w * 2u);
        const size_t stride = row_bytes + 16u;
        uint8_t *buf = (uint8_t *)malloc(stride * h);
        CHECK(buf != NULL);
        memset(buf, 0x5A, stride * h);
        nuwa_pattern_render_raw(buf, stride, bayer14[i].fmt, &cfg);
        const uint16_t *r2 = (const uint16_t *)(buf + 2u * stride);
        const uint16_t *r3 = (const uint16_t *)(buf + 3u * stride);
        const uint32_t exp00 = ((uint32_t)yellow_rgb[bayer14[i].ch00] * 16383u + 127u) / 255u;
        const uint32_t exp10 = ((uint32_t)yellow_rgb[bayer14[i].ch10] * 16383u + 127u) / 255u;
        const uint32_t exp01 = ((uint32_t)yellow_rgb[bayer14[i].ch01] * 16383u + 127u) / 255u;
        const uint32_t exp11 = ((uint32_t)yellow_rgb[bayer14[i].ch11] * 16383u + 127u) / 255u;
        CHECK((r2[12] & 3u) == 0u && (r2[13] & 3u) == 0u);
        CHECK((uint32_t)(r2[12] >> 2) == exp00);
        CHECK((uint32_t)(r2[13] >> 2) == exp10);
        CHECK((uint32_t)(r3[12] >> 2) == exp01);
        CHECK((uint32_t)(r3[13] >> 2) == exp11);
        CHECK(exp00 == ((bayer14[i].ch00 == 2) ? 0u : yellow14));
        CHECK(exp11 == ((bayer14[i].ch11 == 2) ? 0u : yellow14));
        for (uint32_t row = 0; row < h; ++row) {
            for (size_t b = (size_t)w * 2u; b < stride; ++b) {
                CHECK(buf[(size_t)row * stride + b] == 0x5Au);
            }
        }
        free(buf);
    }

    /* 8-bit rggb and bxc8 (BGGR phase). */
    uint8_t *r8 = (uint8_t *)calloc(h, w + 7u);
    CHECK(r8 != NULL);
    memset(r8, 0x5A, h * (w + 7u));
    nuwa_pattern_render_raw(r8, w + 7u, NUWA_PIXFMT_RGGB, &cfg);
    CHECK(r8[2u * (w + 7u) + 12u] == 191u); /* R */
    CHECK(r8[2u * (w + 7u) + 13u] == 191u); /* G */
    CHECK(r8[3u * (w + 7u) + 12u] == 191u); /* G */
    CHECK(r8[3u * (w + 7u) + 13u] == 0u);   /* B */

    memset(r8, 0x5A, h * (w + 7u));
    nuwa_pattern_render_raw(r8, w + 7u, NUWA_PIXFMT_BXC8, &cfg);
    CHECK(r8[2u * (w + 7u) + 12u] == 0u);   /* B */
    CHECK(r8[2u * (w + 7u) + 13u] == 191u); /* G */
    CHECK(r8[3u * (w + 7u) + 12u] == 191u); /* G */
    CHECK(r8[3u * (w + 7u) + 13u] == 191u); /* R */
    for (uint32_t row = 0; row < h; ++row) {
        for (size_t b = w; b < w + 7u; ++b) CHECK(r8[(size_t)row * (w + 7u) + b] == 0x5Au);
    }
    free(r8);

    /* Packed bp10/bp12/bp14: decode group at x=12..15 in yellow row 2 (BGGR). */
    const uint32_t bp10_rb = (uint32_t)((w + 3u) / 4u) * 5u;
    const uint32_t bp12_rb = (uint32_t)((w + 1u) / 2u) * 3u;
    const uint32_t bp14_rb = (uint32_t)((w + 3u) / 4u) * 7u;
    CHECK(nuwa_pattern_raw_row_bytes(NUWA_PIXFMT_BP10, w) == bp10_rb);
    CHECK(nuwa_pattern_raw_row_bytes(NUWA_PIXFMT_BP12, w) == bp12_rb);
    CHECK(nuwa_pattern_raw_row_bytes(NUWA_PIXFMT_BP14, w) == bp14_rb);

    uint8_t *pk = (uint8_t *)malloc((bp14_rb + 16u) * h);
    CHECK(pk != NULL);

    /* bp10 */
    memset(pk, 0x5A, (bp14_rb + 16u) * h);
    nuwa_pattern_render_raw(pk, bp10_rb + 16u, NUWA_PIXFMT_BP10, &cfg);
    {
        const uint8_t *g = pk + 2u * (bp10_rb + 16u) + 3u * 5u; /* group x=12..15 */
        const uint16_t p0 = (uint16_t)(((uint16_t)g[0] << 2) | ((g[4] >> 0) & 3u));
        const uint16_t p1 = (uint16_t)(((uint16_t)g[1] << 2) | ((g[4] >> 2) & 3u));
        const uint16_t p2 = (uint16_t)(((uint16_t)g[2] << 2) | ((g[4] >> 4) & 3u));
        const uint16_t p3 = (uint16_t)(((uint16_t)g[3] << 2) | ((g[4] >> 6) & 3u));
        CHECK(p0 == 0u);
        CHECK(p1 == (uint16_t)((191u * 1023u + 127u) / 255u));
        CHECK(p2 == 0u);
        CHECK(p3 == (uint16_t)((191u * 1023u + 127u) / 255u));
        for (uint32_t row = 0; row < h; ++row) {
            for (size_t b = bp10_rb; b < bp10_rb + 16u; ++b) {
                CHECK(pk[(size_t)row * (bp10_rb + 16u) + b] == 0x5Au);
            }
        }
    }

    /* bp12 */
    memset(pk, 0x5A, (bp14_rb + 16u) * h);
    nuwa_pattern_render_raw(pk, bp12_rb + 16u, NUWA_PIXFMT_BP12, &cfg);
    {
        const uint8_t *g = pk + 2u * (bp12_rb + 16u) + 6u * 3u; /* pair x=12,13 */
        const uint16_t p0 = (uint16_t)(((uint16_t)g[0] << 4) | (g[2] >> 4));
        const uint16_t p1 = (uint16_t)(((uint16_t)g[1] << 4) | (g[2] & 0x0Fu));
        CHECK(p0 == (uint16_t)((0u * 4095u + 127u) / 255u));
        CHECK(p1 == (uint16_t)((191u * 4095u + 127u) / 255u));
        for (uint32_t row = 0; row < h; ++row) {
            for (size_t b = bp12_rb; b < bp12_rb + 16u; ++b) {
                CHECK(pk[(size_t)row * (bp12_rb + 16u) + b] == 0x5Au);
            }
        }
    }

    /* bp14 */
    memset(pk, 0x5A, (bp14_rb + 16u) * h);
    nuwa_pattern_render_raw(pk, bp14_rb + 16u, NUWA_PIXFMT_BP14, &cfg);
    {
        const uint8_t *g = pk + 2u * (bp14_rb + 16u) + 3u * 7u; /* group x=12..15 */
        const uint16_t p0 = (uint16_t)(((uint16_t)(g[4] & 0x3Fu) << 8) | (uint16_t)g[0]);
        const uint16_t p1 = (uint16_t)((((uint16_t)(g[4] >> 6) & 3u) << 12) |
                                       ((uint16_t)(g[5] & 0x0Fu) << 8) | (uint16_t)g[1]);
        const uint16_t p2 = (uint16_t)((((uint16_t)(g[5] >> 4) & 0x0Fu) << 10) |
                                       ((uint16_t)(g[6] & 0x03u) << 8) | (uint16_t)g[2]);
        const uint16_t p3 = (uint16_t)((((uint16_t)(g[6] >> 2) & 0x3Fu) << 8) | (uint16_t)g[3]);
        CHECK(p0 == 0u);
        CHECK(p1 == (uint16_t)((191u * 16383u + 127u) / 255u));
        CHECK(p2 == 0u);
        CHECK(p3 == (uint16_t)((191u * 16383u + 127u) / 255u));
        for (uint32_t row = 0; row < h; ++row) {
            for (size_t b = bp14_rb; b < bp14_rb + 16u; ++b) {
                CHECK(pk[(size_t)row * (bp14_rb + 16u) + b] == 0x5Au);
            }
        }
    }
    free(pk);

    /* Too-small stride guards leave memory untouched for every raw format. */
    uint8_t guard[64];
    const uint32_t raw_fmts[] = {
        NUWA_PIXFMT_BGG4, NUWA_PIXFMT_RGG4, NUWA_PIXFMT_GRB4, NUWA_PIXFMT_GBR4,
        NUWA_PIXFMT_RGGB, NUWA_PIXFMT_BXC8, NUWA_PIXFMT_BP10, NUWA_PIXFMT_BP12, NUWA_PIXFMT_BP14,
    };
    for (size_t i = 0; i < sizeof(raw_fmts) / sizeof(raw_fmts[0]); ++i) {
        memset(guard, 0x33, sizeof(guard));
        nuwa_pattern_render_raw(guard, 1u, raw_fmts[i], &cfg);
        for (size_t b = 0; b < sizeof(guard); ++b) CHECK(guard[b] == 0x33u);
    }
}

static void test_all_formats_odd_dims_and_stride(void) {
    const uint32_t w = 71, h = 39;
    const size_t stride = 512;
    uint8_t *p0 = (uint8_t *)malloc(stride * h);
    uint8_t *p1 = (uint8_t *)malloc(stride * h);
    CHECK(p0 && p1);
    const uint32_t fmts[] = {
        NUWA_PIXFMT_420F, NUWA_PIXFMT_420V, NUWA_PIXFMT_X420, NUWA_PIXFMT_XF20,
        NUWA_PIXFMT_X422, NUWA_PIXFMT_L008, NUWA_PIXFMT_L016, NUWA_PIXFMT_BGRA,
        NUWA_PIXFMT_BGG4, NUWA_PIXFMT_RGG4, NUWA_PIXFMT_GRB4, NUWA_PIXFMT_GBR4,
        NUWA_PIXFMT_RGGB, NUWA_PIXFMT_BXC8, NUWA_PIXFMT_BP10, NUWA_PIXFMT_BP12, NUWA_PIXFMT_BP14,
    };
    NuwaPatternConfig cfg = make_cfg(w, h, 0, 1234);
    for (size_t i = 0; i < sizeof(fmts) / sizeof(fmts[0]); ++i) {
        const uint32_t fmt = fmts[i];
        memset(p0, 0xA5, stride * h);
        memset(p1, 0x5A, stride * h);
        const uint32_t plane1 = (fmt == NUWA_PIXFMT_420F || fmt == NUWA_PIXFMT_420V ||
                                 nuwa_camera_is_10bit_biplanar(fmt))
                                    ? 1u
                                    : 0u;
        CHECK(nuwa_pattern_render_format(p0, stride, plane1 ? p1 : NULL, stride, fmt, &cfg) == 1);
        for (uint32_t row = 0; row < h; ++row) {
            for (size_t b = 0; b < stride; ++b) {
                /* Sanity: format renderer did not leave the padding byte marker intact. */
                if (b >= (size_t)w * 4u) CHECK(p0[(size_t)row * stride + b] == 0xA5u);
            }
        }
    }
    CHECK(nuwa_pattern_render_format(p0, stride, p1, stride, 0x12345678u, &cfg) == 0);
    CHECK(nuwa_pattern_render_format(p0, stride, NULL, stride, NUWA_PIXFMT_420F, &cfg) == 0);
    free(p0);
    free(p1);
}

static void test_timing_helpers(void) {
    CHECK(absdiff_double(nuwa_camera_effective_fps(30.0, 240.0, 240.0, 15.0), 30.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(60.0, 240.0, 60.0, 1.0), 60.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(120.0, 240.0, 120.0, 1.0), 120.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(240.0, 240.0, 240.0, 1.0), 240.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(120.0, 60.0, 240.0, 1.0), 60.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(60.0, 240.0, 30.0, 1.0), 30.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(0.0, 0.0, 0.0, 0.0), 30.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(1000.0, 240.0, 240.0, 1.0), 240.0) < 1e-12);
    CHECK(absdiff_double(nuwa_camera_effective_fps(30.0, 240.0, 240.0, 60.0), 60.0) < 1e-12);

    CHECK(nuwa_camera_interval_ns(30.0) == 33333333u);
    CHECK(nuwa_camera_interval_ns(60.0) == 16666667u);
    CHECK(nuwa_camera_interval_ns(120.0) == 8333333u);
    CHECK(nuwa_camera_interval_ns(240.0) == 4166667u);
    CHECK(nuwa_camera_interval_ns(0.0) == 33333333u);

    int32_t num = 0, den = 0;
    nuwa_camera_cmtime_duration(30.0, &num, &den);
    CHECK(num == 1 && den == 30);
    nuwa_camera_cmtime_duration(60.0, &num, &den);
    CHECK(num == 1 && den == 60);
    nuwa_camera_cmtime_duration(120.0, &num, &den);
    CHECK(num == 1 && den == 120);
    nuwa_camera_cmtime_duration(240.0, &num, &den);
    CHECK(num == 1 && den == 240);
    nuwa_camera_cmtime_duration(29.97, &num, &den);
    CHECK(num == 1000 && den == 29970);

    /* Matrix selection matches nuwa_color_info_for_params. */
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_420F, 1920, 1080, 0, 0) == 0);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_420V, 1920, 1080, 0, 0) == 1);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_420V, 640, 480, 0, 0) == 0);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_X420, 1920, 1080, 0, 1) == 0);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_X420, 1920, 1080, 3, 0) == 1);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_X420, 1920, 1080, 1, 0) == 1);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_XF20, 1920, 1080, 0, 1) == 0);
    CHECK(nuwa_camera_matrix_is_709(NUWA_PIXFMT_X422, 1920, 1080, 0, 0) == 1);
}

static void test_metadata_and_lenses(void) {
    NuwaCameraMetaInput in;
    memset(&in, 0, sizeof(in));
    in.role = NUWA_LENS_BACK_WIDE;
    in.requested_max_fps = 60.0;
    in.max_allowed_fps = 240.0;
    in.format_max_fps = 60.0;
    in.min_fps = 1.0;
    in.focus_mode = 2;
    in.zoom_factor = 1.0;
    in.timestamp_ns = 123456789LL;

    NuwaCameraMetaSample m0, m60, m120;
    in.frame_num = 0;
    nuwa_camera_compute_metadata(&in, &m0);
    in.frame_num = 60;
    nuwa_camera_compute_metadata(&in, &m60);
    in.frame_num = 120;
    nuwa_camera_compute_metadata(&in, &m120);

    CHECK(absdiff_double(m0.current_fps, 60.0) < 1e-12);
    CHECK(m0.exposure_time > 0.0 && m0.exposure_time < 1.0);
    CHECK(m0.gain >= 1.0 && m0.gain <= 16.0);
    CHECK(absdiff_double(m0.iso, 50.0 * m0.gain) < 1e-9);
    CHECK(absdiff_double(m0.fnumber, 1.6) < 1e-12);
    CHECK(absdiff_double(m0.focal_len_35mm, 26.0) < 1e-12);
    CHECK(m0.focus_position >= 0.0 && m0.focus_position <= 255.0);
    CHECK(m0.ae_stable == 1 && m0.af_stable == 1 && m0.awb_stable == 1);
    CHECK(m0.timestamp_ns == 123456789LL && m0.frame_count == 0u);
    CHECK(m0.exif_orientation == 6 && m0.roll_degrees == 90);

    /* Simulated 3A must vary frame-to-frame while staying bounded. */
    CHECK(absdiff_double(m0.exposure_time, m60.exposure_time) > 1e-9);
    CHECK(absdiff_double(m60.exposure_time, m120.exposure_time) > 1e-9);
    CHECK(absdiff_double(m0.gain, m60.gain) > 1e-9);
    CHECK(absdiff_double(m60.gain, m120.gain) > 1e-9);
    CHECK(absdiff_double(m0.lux_level, m60.lux_level) > 1e-6);
    CHECK(m0.lux_level >= 50.0 && m0.lux_level <= 100000.0);
    CHECK(m0.normalized_snr >= 5.0 && m0.normalized_snr <= 60.0);
    CHECK(absdiff_double(m0.focus_position, m120.focus_position) > 1.0);
    CHECK(m0.wb_red >= 0.5 && m0.wb_red <= 2.0);
    CHECK(m0.wb_blue >= 0.5 && m0.wb_blue <= 2.0);
    CHECK(absdiff_double(m0.wb_red, m60.wb_red) > 1e-6 || absdiff_double(m0.wb_blue, m60.wb_blue) > 1e-6);

    /* Front camera: 120 fps, focal 23mm, f/1.9, roll 270 -> EXIF 8. */
    NuwaCameraMetaInput fin;
    memset(&fin, 0, sizeof(fin));
    fin.role = NUWA_LENS_FRONT;
    fin.requested_max_fps = 120.0;
    fin.max_allowed_fps = 240.0;
    fin.format_max_fps = 120.0;
    fin.min_fps = 1.0;
    fin.focus_mode = 2;
    NuwaCameraMetaSample fm;
    nuwa_camera_compute_metadata(&fin, &fm);
    CHECK(absdiff_double(fm.current_fps, 120.0) < 1e-12);
    CHECK(absdiff_double(fm.focal_len_35mm, 23.0) < 1e-12);
    CHECK(absdiff_double(fm.fnumber, 1.9) < 1e-12);
    CHECK(fm.exif_orientation == 8 && fm.roll_degrees == 270);
    CHECK(fm.exposure_time <= 1.0 / 120.0 + 1e-12);

    /* ExposureBias +2 EV increases exposure time and lowers ISO gain. */
    NuwaCameraMetaInput eb = in;
    eb.frame_num = 60;
    eb.exposure_bias = 2.0;
    NuwaCameraMetaSample em;
    nuwa_camera_compute_metadata(&eb, &em);
    CHECK(em.exposure_time > m60.exposure_time);
    CHECK(em.gain <= m60.gain);
    eb.exposure_bias = 100.0;
    nuwa_camera_compute_metadata(&eb, &em);
    CHECK(em.exposure_time <= 1.0);

    /* Manual focus position is reflected in metadata. */
    NuwaCameraMetaInput mf = in;
    mf.has_focus_position = 1;
    mf.focus_position = 200.0;
    NuwaCameraMetaSample mfm;
    nuwa_camera_compute_metadata(&mf, &mfm);
    CHECK(absdiff_double(mfm.focus_position, 200.0) < 1e-12);

    /* Lens descriptors for the optional Tele/Ultra mock streams. */
    CHECK(nuwa_lens_sensor_id(NUWA_LENS_BACK_WIDE) == 0x0703u);
    CHECK(nuwa_lens_sensor_id(NUWA_LENS_FRONT) == 0x0514u);
    CHECK(nuwa_lens_sensor_id(NUWA_LENS_BACK_TELE) == 0x0713u);
    CHECK(nuwa_lens_sensor_id(NUWA_LENS_BACK_ULTRA) == 0x0772u);
    CHECK(strcmp(nuwa_lens_port_type(NUWA_LENS_BACK_WIDE), "PortTypeBack") == 0);
    CHECK(strcmp(nuwa_lens_port_type(NUWA_LENS_FRONT), "PortTypeFront") == 0);
    CHECK(strcmp(nuwa_lens_port_type(NUWA_LENS_BACK_TELE), "PortTypeBackTelephoto") == 0);
    CHECK(strcmp(nuwa_lens_port_type(NUWA_LENS_BACK_ULTRA), "PortTypeBackSuperWide") == 0);
    CHECK(absdiff_double(nuwa_lens_focal_len_35mm(NUWA_LENS_BACK_TELE), 77.0) < 1e-12);
    CHECK(absdiff_double(nuwa_lens_focal_len_35mm(NUWA_LENS_BACK_ULTRA), 14.0) < 1e-12);
    CHECK(nuwa_lens_roll_degrees(NUWA_LENS_BACK_TELE) == 90);
    CHECK(nuwa_lens_exif_orientation(NUWA_LENS_BACK_TELE) == 6);
    CHECK(nuwa_lens_exif_orientation(NUWA_LENS_BACK_ULTRA) == 6);
    CHECK(nuwa_lens_fnumber(NUWA_LENS_BACK_WIDE) > 0.0);
    CHECK(nuwa_lens_pixel_size(NUWA_LENS_BACK_WIDE) > 0.0 &&
          nuwa_lens_pixel_size(NUWA_LENS_BACK_WIDE) < 100.0);
    CHECK(nuwa_lens_fov_degrees(NUWA_LENS_BACK_TELE) < nuwa_lens_fov_degrees(NUWA_LENS_BACK_WIDE));
}

static void test_live_sensor_mapping(void) {
    const uint32_t expect_ids[4] = { 0x0703u, 0x0514u, 0x0713u, 0x0772u };
    const uint32_t expect_core[4] = { 0u, 1u, 0u, 1u };
    const uint32_t expect_bus[4] = { 1u, 1u, 0u, 0u };
    const uint32_t expect_mclk[4] = { 102u, 104u, 103u, 101u };
    const uint32_t expect_rst[4] = { 118u, 120u, 119u, 117u };
    const uint32_t expect_csi[4] = { 2u, 4u, 3u, 5u };
    for (int r = 0; r < 4; ++r) {
        const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role(r);
        CHECK(d != NULL && d->role == r);
        CHECK(d->sensor_id == expect_ids[r]);
        CHECK(d->sensor_model != NULL && d->sensor_model[0] != '\0');
        CHECK(d->mclk_hz == 19200000u);
        CHECK(d->cci_core == expect_core[r]);
        CHECK(d->cci_bus == expect_bus[r]);
        CHECK(d->mclk_gpio == expect_mclk[r]);
        CHECK(d->reset_gpio == expect_rst[r]);
        CHECK(d->csiphy == expect_csi[r]);
        CHECK(nuwa_live_sensor_for_id(d->sensor_id) == d);
        CHECK(nuwa_live_sensor_for_port_type(d->port_type) == d);
        CHECK(nuwa_live_role_is_valid(r));
    }
    CHECK(!nuwa_live_role_is_valid(-1) && !nuwa_live_role_is_valid(4));
    CHECK(nuwa_live_sensor_for_role(4) == NULL);
    CHECK(strcmp(nuwa_live_sensor_for_role(NUWA_LENS_BACK_WIDE)->sensor_model, "IMX989") == 0);
    CHECK(strcmp(nuwa_live_sensor_for_role(NUWA_LENS_FRONT)->sensor_model, "OV32C") == 0);
    CHECK(strcmp(nuwa_live_sensor_for_role(NUWA_LENS_BACK_TELE)->sensor_model, "S5KJN1") == 0);
    CHECK(strcmp(nuwa_live_sensor_for_role(NUWA_LENS_BACK_ULTRA)->sensor_model, "S5KJN1") == 0);
    CHECK(nuwa_live_sensor_for_id(0x1234u) == NULL);
    CHECK(nuwa_live_sensor_for_port_type("PortTypeUnknown") == NULL);
    CHECK(nuwa_live_sensor_for_port_type(NULL) == NULL);
    CHECK(nuwa_live_stream_id(NUWA_LENS_BACK_TELE, 0u) !=
          nuwa_live_stream_id(NUWA_LENS_BACK_ULTRA, 0u));
    CHECK(nuwa_live_ring_slot(5u, 4u) == 1u);
    CHECK(nuwa_live_ring_slot(5u, 0u) == 0u);
    CHECK(nuwa_live_role_for_stream(1) == NUWA_LENS_FRONT);
    CHECK(nuwa_live_role_for_stream(0) == NUWA_LENS_BACK_WIDE);
    uint32_t sw = 0, sh = 0;
    nuwa_live_sensor_dims(NUWA_LENS_FRONT, &sw, &sh);
    CHECK(sw == 3264u && sh == 1836u);
    nuwa_live_sensor_dims(NUWA_LENS_BACK_WIDE, &sw, &sh);
    CHECK(sw == 4096u && sh == 2304u);
    nuwa_live_sensor_dims(NUWA_LENS_BACK_TELE, &sw, &sh);
    CHECK(sw == 4080u && sh == 2296u);
    nuwa_live_sensor_dims(NUWA_LENS_BACK_ULTRA, &sw, &sh);
    CHECK(sw == 4080u && sh == 2296u);
}

static void test_live_validation_and_flash(void) {
    NuwaLiveInfo info;
    memset(&info, 0, sizeof(info));
    info.abi_version = NUWA_LIVE_ABI_VERSION;
    info.sensor_count = 4u;
    for (int r = 0; r < 4; ++r) info.sensor_ids[r] = nuwa_live_sensor_for_role(r)->sensor_id;
    info.max_width = 4224u;
    info.max_height = 3024u;
    info.max_fps = 120u;
    info.ring_bytes = 65536u;
    CHECK(nuwa_live_info_valid(&info));
    info.abi_version = 1u;
    CHECK(!nuwa_live_info_valid(&info));
    info.abi_version = NUWA_LIVE_ABI_VERSION + 1u;
    CHECK(!nuwa_live_info_valid(&info));
    info.abi_version = NUWA_LIVE_ABI_VERSION;
    CHECK(nuwa_live_info_valid(&info));
    info.sensor_count = 0u;
    CHECK(!nuwa_live_info_valid(&info));
    info.sensor_count = 5u;
    CHECK(!nuwa_live_info_valid(&info));
    info.sensor_count = 4u;
    info.sensor_ids[3] = info.sensor_ids[0];
    CHECK(!nuwa_live_info_valid(&info));
    info.sensor_ids[3] = 0x0772u;
    info.sensor_ids[2] = 0u;
    CHECK(!nuwa_live_info_valid(&info));
    info.sensor_ids[2] = 0x0713u;
    info.max_width = 8u; CHECK(!nuwa_live_info_valid(&info)); info.max_width = 4224u;
    info.max_width = 9000u; CHECK(!nuwa_live_info_valid(&info)); info.max_width = 4224u;
    info.max_height = 9000u; CHECK(!nuwa_live_info_valid(&info)); info.max_height = 3024u;
    info.max_fps = 0u; CHECK(!nuwa_live_info_valid(&info)); info.max_fps = 241u;
    CHECK(!nuwa_live_info_valid(&info)); info.max_fps = 120u;
    info.ring_bytes = 512u; CHECK(!nuwa_live_info_valid(&info)); info.ring_bytes = 65536u;
    CHECK(nuwa_live_info_valid(&info));
    CHECK(!nuwa_live_info_valid(NULL));

    NuwaLiveStreamReq req;
    memset(&req, 0, sizeof(req));
    req.role = NUWA_LENS_BACK_WIDE;
    req.sensor_id = 0x0703u;
    req.stream_id = nuwa_live_stream_id(NUWA_LENS_BACK_WIDE, 0u);
    req.width = 4224u;
    req.height = 3024u;
    req.pixel_format = NUWA_LIVE_FMT_RAW10;
    req.fps = 60u;
    CHECK(nuwa_live_stream_req_valid(&req));
    req.sensor_id = 0x0514u; CHECK(!nuwa_live_stream_req_valid(&req)); req.sensor_id = 0x0703u;
    req.stream_id = 0u; CHECK(!nuwa_live_stream_req_valid(&req));
    req.stream_id = nuwa_live_stream_id(NUWA_LENS_BACK_WIDE, 0u);
    req.width = 4225u; CHECK(!nuwa_live_stream_req_valid(&req)); req.width = 16u;
    CHECK(!nuwa_live_stream_req_valid(&req)); req.width = 4224u;
    req.height = 3023u; CHECK(!nuwa_live_stream_req_valid(&req)); req.height = 3024u;
    req.fps = 0u; CHECK(!nuwa_live_stream_req_valid(&req)); req.fps = 300u;
    CHECK(!nuwa_live_stream_req_valid(&req)); req.fps = 60u;
    req.pixel_format = 0x12345678u; CHECK(!nuwa_live_stream_req_valid(&req));
    req.pixel_format = NUWA_LIVE_FMT_RAW10;
    req.role = 4u; CHECK(!nuwa_live_stream_req_valid(&req));
    CHECK(!nuwa_live_stream_req_valid(NULL));

    NuwaLiveFlashDecision d = nuwa_live_flash_decide("ForceFlashOff", 900u, 0, 1);
    CHECK(d.force_off == 1 && d.level_milli == 0u && d.torch_requested == 0);
    d = nuwa_live_flash_decide("Off", 0u, 0, 1);
    CHECK(d.force_off == 0 && d.flash_on == 0 && d.level_milli == 0u);
    d = nuwa_live_flash_decide("On", 0u, 0, 1);
    CHECK(d.flash_on == 1 && d.level_milli == 0u && d.torch_requested == 0);
    d = nuwa_live_flash_decide("Auto", 0u, 0, 1);
    CHECK(d.flash_on == 1 && d.level_milli == 0u && d.torch_requested == 0);
    d = nuwa_live_flash_decide("off", 0u, 0, 1);
    CHECK(d.level_milli == 0u);
    d = nuwa_live_flash_decide("On", 400u, 0, 1);
    CHECK(d.torch_requested == 1 && d.level_milli == 400u && d.flash_on == 0);
    d = nuwa_live_flash_decide("On", 2500u, 0, 1);
    CHECK(d.level_milli == 1000u);
    d = nuwa_live_flash_decide("On", 800u, 1, 1);
    CHECK(d.force_off == 1 && d.level_milli == 0u);
    d = nuwa_live_flash_decide("On", 0u, 0, 0);
    CHECK(d.force_off == 1 && d.level_milli == 0u);
    d = nuwa_live_flash_decide(NULL, 0u, 0, 1);
    CHECK(d.level_milli == 0u && d.force_off == 0 && d.flash_on == 0);
    CHECK(nuwa_live_torch_milli_from_fraction(0.0) == 0u);
    CHECK(nuwa_live_torch_milli_from_fraction(0.001) == 1u);
    CHECK(nuwa_live_torch_milli_from_fraction(0.5) == 500u);
    CHECK(nuwa_live_torch_milli_from_fraction(1.0) == 1000u);
    CHECK(nuwa_live_torch_milli_from_fraction(1.5) == 1000u);
    CHECK(nuwa_live_torch_milli_from_fraction(-0.5) == 0u);
    CHECK(nuwa_live_reprobe_delay_ms(0u) == 250u);
    CHECK(nuwa_live_reprobe_delay_ms(1u) == 250u);
    CHECK(nuwa_live_reprobe_delay_ms(2u) == 500u);
    CHECK(nuwa_live_reprobe_delay_ms(3u) == 1000u);
    CHECK(nuwa_live_reprobe_delay_ms(4u) == 2000u);
    CHECK(nuwa_live_reprobe_delay_ms(5u) == 4000u);
    CHECK(nuwa_live_reprobe_delay_ms(6u) == 8000u);
    CHECK(nuwa_live_reprobe_delay_ms(20u) == 8000u);
    CHECK(NUWA_LIVE_PROBE_MAX_ATTEMPTS == 16u);
}

static void test_live_torch_state_and_unmap(void) {
    NuwaLiveTorchSnapshot s;
    memset(&s, 0, sizeof(s));
    s.generation = 1u;
    NuwaLiveTorchPlan p = nuwa_live_torch_plan(&s);
    CHECK(p.target_milli == 0u && p.needs_apply == 0 && p.generation == 1u && p.was_invalidated == 0);

    s.desired_milli = 600u;
    p = nuwa_live_torch_plan(&s);
    CHECK(p.target_milli == 600u && p.needs_apply == 1);
    CHECK(!nuwa_live_torch_superseded(&s, &p));
    NuwaLiveTorchSnapshot now = s;
    now.generation = 2u;
    CHECK(nuwa_live_torch_superseded(&now, &p));
    NuwaLiveTorchSnapshot retarget = s;
    retarget.desired_milli = 250u;
    CHECK(nuwa_live_torch_superseded(&retarget, &p));

    /* Failed apply keeps retryable state; successful commit advances applied. */
    NuwaLiveTorchSnapshot commit = s;
    CHECK(nuwa_live_torch_commit(&commit, 600u, 0) == 0u && commit.applied_milli == 0u);
    CHECK(nuwa_live_torch_plan(&commit).needs_apply == 1);
    CHECK(nuwa_live_torch_commit(&commit, 600u, 1) == 600u && commit.applied_milli == 600u);
    CHECK(nuwa_live_torch_plan(&commit).needs_apply == 0);

    /* Invalidation forces target 0 even with a stale desired level. */
    NuwaLiveTorchSnapshot inv = commit;
    inv.invalidated = 1;
    inv.generation = 3u;
    p = nuwa_live_torch_plan(&inv);
    CHECK(p.target_milli == 0u && p.needs_apply == 1 && p.was_invalidated == 1);
    CHECK(!nuwa_live_torch_superseded(&inv, &p));
    NuwaLiveTorchSnapshot uninv = inv;
    uninv.invalidated = 0;
    CHECK(nuwa_live_torch_superseded(&uninv, &p));

    /* Over-range desired is clamped to 1000. */
    NuwaLiveTorchSnapshot hi = s;
    hi.desired_milli = 5000u;
    p = nuwa_live_torch_plan(&hi);
    CHECK(p.target_milli == 1000u && p.needs_apply == 1);

    /* MapMemory64 partial mapping must be unmapped before closing. */
    CHECK(nuwa_live_map_result_needs_unmap(0, 0x1000u, 4096u, 65536u) == 1);
    CHECK(nuwa_live_map_result_needs_unmap(0, 0x1000u, 65536u, 65536u) == 0);
    CHECK(nuwa_live_map_result_needs_unmap(0, 0x1000u, 131072u, 65536u) == 0);
    CHECK(nuwa_live_map_result_needs_unmap(1, 0x1000u, 4096u, 65536u) == 0);
    CHECK(nuwa_live_map_result_needs_unmap(0, 0u, 0u, 65536u) == 0);
}

static void raw10_put4(uint8_t *row, uint32_t x, uint16_t p0, uint16_t p1, uint16_t p2, uint16_t p3) {
    uint8_t *g = row + (size_t)(x / 4u) * 5u;
    g[0] = (uint8_t)(p0 >> 2);
    g[1] = (uint8_t)(p1 >> 2);
    g[2] = (uint8_t)(p2 >> 2);
    g[3] = (uint8_t)(p3 >> 2);
    g[4] = (uint8_t)(((p0 & 3u) << 0) | ((p1 & 3u) << 2) | ((p2 & 3u) << 4) | ((p3 & 3u) << 6));
}

static void fill_raw10_bayer(uint8_t *buf, size_t stride, uint32_t w, uint32_t h,
                             uint16_t r, uint16_t g, uint16_t b) {
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = buf + (size_t)y * stride;
        const int yodd = (int)(y & 1u);
        for (uint32_t x = 0; x < w; x += 4u) {
            uint16_t p[4];
            for (uint32_t i = 0; i < 4u; ++i) {
                const uint32_t px = (x + i) & 1u;
                if (!yodd) p[i] = (px == 0u) ? b : g;
                else p[i] = (px == 0u) ? g : r;
            }
            raw10_put4(row, x, p[0], p[1], p[2], p[3]);
        }
    }
}

static void test_live_raw10_convert(void) {
    const uint32_t w = 16u, h = 16u;
    const size_t stride = 24u;
    uint8_t *raw = (uint8_t *)calloc((size_t)h, stride);
    CHECK(raw != NULL);
    NuwaLiveFrameDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.magic = NUWA_LIVE_FRAME_MAGIC;
    desc.abi_version = NUWA_LIVE_ABI_VERSION;
    desc.role = NUWA_LENS_BACK_WIDE;
    desc.sensor_id = 0x0703u;
    desc.stream_id = nuwa_live_stream_id(NUWA_LENS_BACK_WIDE, 0u);
    desc.width = w;
    desc.height = h;
    desc.stride = (uint32_t)stride;
    desc.dma_offset = 0u;
    desc.size = (uint64_t)stride * h;
    desc.seq = 1u;
    desc.pts_ns = 123456789LL;
    desc.pixel_format = NUWA_LIVE_FMT_RAW10;
    desc.bayer_phase = NUWA_BAYER_BGGR;
    CHECK(nuwa_live_frame_desc_valid(&desc, stride * h));
    CHECK(nuwa_live_frame_payload_valid(&desc, stride * h));
    CHECK(!nuwa_live_frame_payload_valid(&desc, stride * h - 1u));
    {
        NuwaLiveFrameDesc bad = desc; bad.magic = 0u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.sensor_id = 0x0514u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.width = 15u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.stride = 19u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.bayer_phase = 4u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.stream_id = 0u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        bad = desc; bad.dma_offset = 1u;
        CHECK(!nuwa_live_frame_desc_valid(&bad, stride * h));
        CHECK(!nuwa_live_frame_desc_valid(&desc, stride * h - 1u));
    }
    CHECK(nuwa_live_raw10_row_bytes(w) == 20u);
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_420F));
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_420V));
    CHECK(nuwa_live_format_supported(NUWA_LIVE_PIXFMT_YUY2));
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_X420));
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_XF20));
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_X422));
    CHECK(nuwa_live_format_supported(NUWA_PIXFMT_BGRA));
    CHECK(!nuwa_live_format_supported(NUWA_PIXFMT_L008));

    const uint32_t dw = 8u, dh = 8u;
    const size_t ys = (size_t)dw + 5u;
    const size_t uvs = (size_t)dw + 7u;
    uint8_t ybuf[512], uvbuf[512];

    /* White: 420F full-range 255/128, 420V video-range 235/128. */
    fill_raw10_bayer(raw, stride, w, h, 1023u, 1023u, 1023u);
    memset(ybuf, 0x5A, sizeof(ybuf));
    memset(uvbuf, 0x5A, sizeof(uvbuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420F, dw, dh,
                                  ybuf, ys, uvbuf, uvs));
    for (uint32_t dy = 0; dy < dh; ++dy) {
        for (uint32_t dx = 0; dx < dw; ++dx) CHECK(ybuf[(size_t)dy * ys + dx] == 255u);
        for (size_t c = dw; c < ys; ++c) CHECK(ybuf[(size_t)dy * ys + c] == 0x5Au);
    }
    for (uint32_t ur = 0; ur < dh / 2u; ++ur) {
        for (uint32_t dx = 0; dx < dw; dx += 2u) {
            CHECK(uvbuf[(size_t)ur * uvs + dx] == 128u);
            CHECK(uvbuf[(size_t)ur * uvs + dx + 1u] == 128u);
        }
        for (size_t c = dw; c < uvs; ++c) CHECK(uvbuf[(size_t)ur * uvs + c] == 0x5Au);
    }

    memset(ybuf, 0x5A, sizeof(ybuf));
    memset(uvbuf, 0x5A, sizeof(uvbuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420V, dw, dh,
                                  ybuf, ys, uvbuf, uvs));
    for (uint32_t dy = 0; dy < dh; ++dy) {
        for (uint32_t dx = 0; dx < dw; ++dx) CHECK(ybuf[(size_t)dy * ys + dx] == 235u);
    }
    for (uint32_t ur = 0; ur < dh / 2u; ++ur) {
        for (uint32_t dx = 0; dx < dw; dx += 2u) {
            CHECK(uvbuf[(size_t)ur * uvs + dx] == 128u);
            CHECK(uvbuf[(size_t)ur * uvs + dx + 1u] == 128u);
        }
    }

    /* 10-bit biplanar formats: MSB-aligned, white video 940 / full 1023. */
    const size_t ys16 = (size_t)dw * 2u + 6u;
    const size_t uvs16 = (size_t)dw * 2u + 8u;
    uint8_t y16[512], uv16[512];
    struct { uint32_t fmt; uint16_t exp_y; } ten[] = {
        { NUWA_PIXFMT_X420, 0xEB00u },
        { NUWA_PIXFMT_XF20, 0xFFC0u },
        { NUWA_PIXFMT_X422, 0xEB00u },
    };
    for (size_t ti = 0; ti < sizeof(ten) / sizeof(ten[0]); ++ti) {
        memset(y16, 0x5A, sizeof(y16));
        memset(uv16, 0x5A, sizeof(uv16));
        CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, ten[ti].fmt, dw, dh,
                                      y16, ys16, uv16, uvs16));
        const uint32_t uv_rows = (ten[ti].fmt == NUWA_PIXFMT_X422) ? dh : (dh / 2u);
        for (uint32_t dy = 0; dy < dh; ++dy) {
            const uint16_t *row = (const uint16_t *)(y16 + (size_t)dy * ys16);
            for (uint32_t dx = 0; dx < dw; ++dx) {
                CHECK(row[dx] == ten[ti].exp_y);
                CHECK((row[dx] & 0x003Fu) == 0u);
            }
            for (size_t b = (size_t)dw * 2u; b < ys16; ++b) CHECK(y16[(size_t)dy * ys16 + b] == 0x5Au);
        }
        for (uint32_t ur = 0; ur < uv_rows; ++ur) {
            const uint16_t *row = (const uint16_t *)(uv16 + (size_t)ur * uvs16);
            for (uint32_t dx = 0; dx < dw; dx += 2u) {
                CHECK(row[dx] == 0x8000u && row[dx + 1u] == 0x8000u);
            }
            for (size_t b = (size_t)dw * 2u; b < uvs16; ++b) CHECK(uv16[(size_t)ur * uvs16 + b] == 0x5Au);
        }
    }

    /* YUY2 packed video-range: Y0 U Y1 V per 2 pixels. */
    const size_t yuy_s = (size_t)dw * 2u + 4u;
    memset(ybuf, 0x5A, sizeof(ybuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_LIVE_PIXFMT_YUY2, dw, dh,
                                  ybuf, yuy_s, NULL, 0u));
    for (uint32_t dy = 0; dy < dh; ++dy) {
        for (uint32_t dx = 0; dx < dw; dx += 2u) {
            const uint8_t *p = ybuf + (size_t)dy * yuy_s + dx * 2u;
            CHECK(p[0] == 235u && p[1] == 128u && p[2] == 235u && p[3] == 128u);
        }
        for (size_t c = (size_t)dw * 2u; c < yuy_s; ++c) CHECK(ybuf[(size_t)dy * yuy_s + c] == 0x5Au);
    }

    /* BGRA packed: B,G,R,A = 255,255,255,255. */
    const size_t bg_s = (size_t)dw * 4u + 4u;
    memset(ybuf, 0x5A, sizeof(ybuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_BGRA, dw, dh,
                                  ybuf, bg_s, NULL, 0u));
    for (uint32_t dy = 0; dy < dh; ++dy) {
        for (uint32_t dx = 0; dx < dw; ++dx) {
            const uint8_t *p = ybuf + (size_t)dy * bg_s + dx * 4u;
            CHECK(p[0] == 255u && p[1] == 255u && p[2] == 255u && p[3] == 255u);
        }
        for (size_t c = (size_t)dw * 4u; c < bg_s; ++c) CHECK(ybuf[(size_t)dy * bg_s + c] == 0x5Au);
    }

    /* Colored YUY2: red/blue pair averages U/V across both pixels (video range). */
    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = raw + (size_t)y * stride;
        const int yodd = (int)(y & 1u);
        for (uint32_t x = 0; x < w; x += 4u) {
            if (!yodd) raw10_put4(row, x, 0u, 0u, 1023u, 0u);
            else raw10_put4(row, x, 0u, 1023u, 0u, 0u);
        }
    }
    memset(ybuf, 0x5A, sizeof(ybuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_LIVE_PIXFMT_YUY2, dw, dh,
                                  ybuf, yuy_s, NULL, 0u));
    for (uint32_t dy = 0; dy < dh; ++dy) {
        for (uint32_t dx = 0; dx < dw; dx += 2u) {
            const uint8_t *p = ybuf + (size_t)dy * yuy_s + dx * 2u;
            CHECK(p[0] == 82u && p[1] == 165u && p[2] == 41u && p[3] == 175u);
        }
        for (size_t c = (size_t)dw * 2u; c < yuy_s; ++c) CHECK(ybuf[(size_t)dy * yuy_s + c] == 0x5Au);
    }

    /* Black and red give expected full-range/video-range YCbCr. */
    fill_raw10_bayer(raw, stride, w, h, 0u, 0u, 0u);
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420F, dw, dh,
                                  ybuf, ys, uvbuf, uvs));
    CHECK(ybuf[0] == 0u && uvbuf[0] == 128u && uvbuf[1] == 128u);
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420V, dw, dh,
                                  ybuf, ys, uvbuf, uvs));
    CHECK(ybuf[0] == 16u);
    fill_raw10_bayer(raw, stride, w, h, 1023u, 0u, 0u);
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420F, dw, dh,
                                  ybuf, ys, uvbuf, uvs));
    CHECK(ybuf[0] == 77u && uvbuf[0] == 85u && uvbuf[1] == 255u);

    /* Odd destination dimensions stay padded/in-bounds. */
    const uint32_t odw = 7u, odh = 5u;
    const size_t oys = (size_t)odw + 2u;
    const size_t ouvs = (size_t)((odw + 1u) & ~1u) + 2u;
    memset(ybuf, 0x5A, sizeof(ybuf));
    memset(uvbuf, 0x5A, sizeof(uvbuf));
    CHECK(nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420V, odw, odh,
                                  ybuf, oys, uvbuf, ouvs));
    for (uint32_t dy = 0; dy < odh; ++dy) {
        for (size_t c = odw; c < oys; ++c) CHECK(ybuf[(size_t)dy * oys + c] == 0x5Au);
    }
    for (uint32_t ur = 0; ur < (odh + 1u) / 2u; ++ur) {
        for (size_t c = (odw + 1u) & ~1u; c < ouvs; ++c) {
            CHECK(uvbuf[(size_t)ur * ouvs + c] == 0x5Au);
        }
    }

    /* Unsupported format / too-small stride leave output untouched. */
    memset(ybuf, 0x66, sizeof(ybuf));
    memset(uvbuf, 0x66, sizeof(uvbuf));
    CHECK(!nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_L008, dw, dh,
                                   ybuf, ys, uvbuf, uvs));
    CHECK(!nuwa_live_convert_raw10(&desc, raw, stride * h, NUWA_PIXFMT_420F, dw, dh,
                                   ybuf, dw - 1u, uvbuf, uvs));
    CHECK(!nuwa_live_convert_raw10(&desc, NULL, stride * h, NUWA_PIXFMT_420F, dw, dh,
                                   ybuf, ys, uvbuf, uvs));
    for (size_t i = 0; i < sizeof(ybuf); ++i) CHECK(ybuf[i] == 0x66u);
    for (size_t i = 0; i < sizeof(uvbuf); ++i) CHECK(uvbuf[i] == 0x66u);
    free(raw);
}

typedef struct {
    NuwaLiveInfo info;
    int info_rc;
    int fail_start;
    int fail_grab;
    int bad_start_reply;
    int start_calls;
    int stop_calls;
    int grab_calls;
    int release_calls;
    int power_state[4];
    uint32_t torch_last;
    uint8_t dma[4096];
    uint8_t *large;
    NuwaLiveStreamReq last_start;
    uint64_t released_seq;
    NuwaLiveFrameDesc frame_desc;
} FakeLiveCtx;

static int fake_get_info(void *ctx, NuwaLiveInfo *out) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c || !out) return -1;
    if (c->info_rc != 0) return c->info_rc;
    *out = c->info;
    return 0;
}

static int fake_set_power(void *ctx, uint32_t role, int on) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c || role >= 4u) return -1;
    c->power_state[role] = on ? 1 : 0;
    return 0;
}

static int fake_start_stream(void *ctx, NuwaLiveStreamReq *req) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c || !req) return -1;
    c->start_calls++;
    c->last_start = *req;
    if (c->fail_start) return -1;
    if (c->bad_start_reply) req->stream_id = 0xdead0001u;
    else if (req->stream_id == 0u) req->stream_id = nuwa_live_stream_id(req->role, 0u);
    return 0;
}

static int fake_stop_stream(void *ctx, uint32_t stream_id) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c || stream_id == 0u) return -1;
    c->stop_calls++;
    return 0;
}

static int fake_grab_frame(void *ctx, uint32_t stream_id, NuwaLiveFrameDesc *desc_out,
                           const uint8_t **data_out, size_t *bytes_out) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c || !desc_out || !data_out || !bytes_out) return -1;
    (void)stream_id;
    c->grab_calls++;
    if (c->fail_grab) return -1;
    *desc_out = c->frame_desc;
    *data_out = c->large ? c->large : c->dma;
    *bytes_out = c->large ? c->info.ring_bytes : sizeof(c->dma);
    return 0;
}

static int fake_release_frame(void *ctx, uint32_t stream_id, uint64_t seq) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c) return -1;
    (void)stream_id;
    c->released_seq = seq;
    c->release_calls++;
    return 0;
}

static int fake_set_torch(void *ctx, uint32_t level_milli) {
    FakeLiveCtx *c = (FakeLiveCtx *)ctx;
    if (!c) return -1;
    c->torch_last = level_milli;
    return 0;
}

static const NuwaLiveClientOps kFakeLiveOps = {
    .ctx = NULL,
    .get_info = fake_get_info,
    .set_power = fake_set_power,
    .start_stream = fake_start_stream,
    .stop_stream = fake_stop_stream,
    .grab_frame = fake_grab_frame,
    .release_frame = fake_release_frame,
    .set_torch = fake_set_torch,
};

static void test_live_client_fake_ops(void) {
    FakeLiveCtx c;
    memset(&c, 0, sizeof(c));
    c.info.abi_version = NUWA_LIVE_ABI_VERSION;
    c.info.sensor_count = 4u;
    for (int r = 0; r < 4; ++r) c.info.sensor_ids[r] = nuwa_live_sensor_for_role(r)->sensor_id;
    c.info.max_width = 4224u;
    c.info.max_height = 3024u;
    c.info.max_fps = 120u;
    c.info.ring_bytes = (uint32_t)sizeof(c.dma);
    NuwaLiveClientOps ops = kFakeLiveOps;
    ops.ctx = &c;
    NuwaLiveClientState st;

    c.info_rc = -1;
    CHECK(!nuwa_live_client_init(&st, &ops));
    CHECK(st.initialized == 1 && st.available == 0);
    CHECK(!nuwa_live_client_start(&st, NUWA_LENS_BACK_TELE, 64u, 64u, 30u, 0u, NULL));
    CHECK(c.start_calls == 0);
    c.info_rc = 0;
    c.info.abi_version = 99u;
    CHECK(!nuwa_live_client_init(&st, &ops));
    CHECK(st.available == 0);
    c.info.abi_version = NUWA_LIVE_ABI_VERSION;
    CHECK(!nuwa_live_client_init(&st, NULL));
    CHECK(st.initialized == 1 && st.available == 0);
    CHECK(nuwa_live_client_init(&st, &ops) == 1);
    CHECK(st.available == 1);

    /* Nonzero expected stream_id and matching start reply are required. */
    c.bad_start_reply = 1;
    uint32_t sid_bad = 0u;
    CHECK(!nuwa_live_client_start(&st, NUWA_LENS_BACK_WIDE, 64u, 64u, 30u, 0u, &sid_bad));
    CHECK(sid_bad == 0u && c.power_state[NUWA_LENS_BACK_WIDE] == 0);
    CHECK(!st.streams[0].active && !st.streams[1].active && !st.streams[2].active && !st.streams[3].active);
    c.bad_start_reply = 0;
    c.start_calls = 0;

    /* Generic adapter slots with fake ops; the actual source is exclusive. */
    uint32_t sid_t = 0u, sid_u = 0u;
    CHECK(nuwa_live_client_start(&st, NUWA_LENS_BACK_TELE, 32u, 32u, 60u, 0u, &sid_t));
    CHECK(nuwa_live_client_start(&st, NUWA_LENS_BACK_ULTRA, 32u, 32u, 60u, 0u, &sid_u));
    CHECK(sid_t != 0u && sid_u != 0u && sid_t != sid_u);
    CHECK(c.start_calls == 2);
    CHECK(c.power_state[NUWA_LENS_BACK_TELE] == 1);
    CHECK(c.power_state[NUWA_LENS_BACK_ULTRA] == 1);
    uint32_t again = 0u;
    CHECK(nuwa_live_client_start(&st, NUWA_LENS_BACK_TELE, 32u, 32u, 60u, 0u, &again));
    CHECK(again == sid_t && c.start_calls == 2);
    CHECK(!nuwa_live_client_start(&st, NUWA_LENS_BACK_TELE, 32u, 32u, 30u, 0u, &again));
    CHECK(!again && c.start_calls == 2);

    const uint32_t w = 32u, h = 32u;
    const size_t stride = 40u;
    const uint32_t raw_size = (uint32_t)(stride * h);
    memset(&c.frame_desc, 0, sizeof(c.frame_desc));
    c.frame_desc.magic = NUWA_LIVE_FRAME_MAGIC;
    c.frame_desc.abi_version = NUWA_LIVE_ABI_VERSION;
    c.frame_desc.role = NUWA_LENS_BACK_TELE;
    c.frame_desc.sensor_id = 0x0713u;
    c.frame_desc.stream_id = sid_t;
    c.frame_desc.width = w;
    c.frame_desc.height = h;
    c.frame_desc.stride = (uint32_t)stride;
    c.frame_desc.dma_offset = 0u;
    c.frame_desc.size = raw_size;
    c.frame_desc.seq = 7u;
    c.frame_desc.pts_ns = 987654321LL;
    c.frame_desc.pixel_format = NUWA_LIVE_FMT_RAW10;
    c.frame_desc.bayer_phase = NUWA_BAYER_BGGR;
    fill_raw10_bayer(c.dma, stride, w, h, 1023u, 1023u, 1023u);

    uint8_t y[256], uv[256];
    memset(y, 0, sizeof(y));
    memset(uv, 0, sizeof(uv));
    CHECK(nuwa_live_client_grab_convert(&st, sid_t, NUWA_PIXFMT_420F, 8u, 8u, y, 8u, uv, 8u) == 1);
    CHECK(c.grab_calls == 1 && c.release_calls == 1);
    CHECK(y[0] == 255u && uv[0] == 128u && uv[1] == 128u);

    /* A new sequence cannot rescue a mismatched stream_id. */
    c.frame_desc.seq = 8u;
    c.frame_desc.stream_id = sid_u;
    CHECK(!nuwa_live_client_grab_convert(&st, sid_t, NUWA_PIXFMT_420F, 8u, 8u, y, 8u, uv, 8u));
    CHECK(c.release_calls == 2);
    c.frame_desc.stream_id = sid_t;

    /* Corrupt descriptor / grab failure drop the frame. */
    c.frame_desc.magic = 0u;
    CHECK(!nuwa_live_client_grab_convert(&st, sid_t, NUWA_PIXFMT_420F, 8u, 8u, y, 8u, uv, 8u));
    CHECK(c.release_calls == 3);
    c.frame_desc.magic = NUWA_LIVE_FRAME_MAGIC;
    c.fail_grab = 1;
    CHECK(!nuwa_live_client_grab_convert(&st, sid_t, NUWA_PIXFMT_420F, 8u, 8u, y, 8u, uv, 8u));
    c.fail_grab = 0;

    /* Red Ultra frame in video-range 420V. */
    c.frame_desc.role = NUWA_LENS_BACK_ULTRA;
    c.frame_desc.sensor_id = 0x0772u;
    c.frame_desc.stream_id = sid_u;
    fill_raw10_bayer(c.dma, stride, w, h, 1023u, 0u, 0u);
    memset(y, 0, sizeof(y));
    memset(uv, 0, sizeof(uv));
    CHECK(nuwa_live_client_grab_convert(&st, sid_u, NUWA_PIXFMT_420V, 8u, 8u, y, 8u, uv, 8u) == 1);
    CHECK(y[0] == 82u && uv[0] == 90u && uv[1] == 240u);

    CHECK(nuwa_live_client_set_torch(&st, 750u) == 1);
    CHECK(c.torch_last == 750u && st.active_torch_milli == 750u);
    CHECK(nuwa_live_client_set_torch(&st, 5000u) == 1);
    CHECK(c.torch_last == 1000u && st.active_torch_milli == 1000u);

    CHECK(nuwa_live_client_stop(&st, sid_u) == 1);
    CHECK(c.stop_calls == 1 && c.power_state[NUWA_LENS_BACK_ULTRA] == 0);
    CHECK(!nuwa_live_client_grab_convert(&st, sid_u, NUWA_PIXFMT_420V, 8u, 8u, y, 8u, uv, 8u));
    CHECK(!nuwa_live_client_stop(&st, 0xdeadbeefu));

    uint32_t sid_w = 0u, sid_f = 0u;
    CHECK(nuwa_live_client_start(&st, NUWA_LENS_BACK_WIDE, 64u, 64u, 30u, 0u, &sid_w));
    CHECK(nuwa_live_client_start(&st, NUWA_LENS_FRONT, 64u, 64u, 30u, 0u, &sid_f));
    CHECK(sid_w != 0u && sid_f != 0u);
    nuwa_live_client_stop_all(&st);
    CHECK(c.stop_calls == 4);
    CHECK(c.power_state[NUWA_LENS_BACK_TELE] == 0);
    CHECK(c.power_state[NUWA_LENS_BACK_WIDE] == 0);
    CHECK(c.power_state[NUWA_LENS_FRONT] == 0);
    CHECK(st.active_torch_milli == 0u);
}

static void test_live_fanout(void) {
    FakeLiveCtx c = {0};
    c.info.abi_version = NUWA_LIVE_ABI_VERSION;
    c.info.sensor_count = 4;
    for (int r = 0; r < 4; ++r) c.info.sensor_ids[r] = nuwa_lens_sensor_id(r);
    c.info.max_width = 4096;
    c.info.max_height = 2304;
    c.info.max_fps = 30;
    c.info.ring_bytes = 5120u * 2304u;
    c.large = malloc(c.info.ring_bytes);
    CHECK(c.large != NULL);
    memset(c.large, 0xff, c.info.ring_bytes);
    NuwaLiveClientOps ops = kFakeLiveOps;
    ops.ctx = &c;
    NuwaLiveClientState client;
    NuwaLiveSource src = {0};
    NuwaLiveStills q = {0};
    NuwaLiveFrame frame, competing;
    int a = 1, b = 2;
    CHECK(nuwa_live_client_init(&client, &ops));
    --client.info.ring_bytes;
    CHECK(!nuwa_live_source_open(&src, &client, &a, 0) && c.start_calls == 0);
    ++client.info.ring_bytes;
    c.fail_start = 1;
    CHECK(!nuwa_live_source_open(&src, &client, &a, 0));
    CHECK(!src.owner && !src.stream_id && !c.power_state[0]);
    c.fail_start = 0;
    CHECK(nuwa_live_source_open(&src, &client, &a, 0));
    CHECK(c.last_start.width == 4096 && c.last_start.height == 2304 && c.last_start.fps == 30);
    CHECK(!nuwa_live_source_open(&src, &client, &b, 0));
    CHECK(!nuwa_live_source_open(&src, &client, &a, 1));
    const uint64_t firstTicket = nuwa_live_still_push(&q, &a, 100);
    const uint64_t secondTicket = nuwa_live_still_push(&q, &b, 101);
    CHECK(firstTicket && secondTicket && firstTicket != secondTicket);
    c.frame_desc = (NuwaLiveFrameDesc){ .magic = NUWA_LIVE_FRAME_MAGIC, .abi_version = NUWA_LIVE_ABI_VERSION,
        .role = 0, .sensor_id = 0x0703, .stream_id = src.stream_id, .width = 4096, .height = 2304,
        .stride = 5120, .size = c.info.ring_bytes, .pixel_format = NUWA_LIVE_FMT_RAW10, .bayer_phase = NUWA_BAYER_BGGR };
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &frame)); /* no IRQ */
    CHECK(nuwa_live_still_front(&q) == &a && c.release_calls == 1);
    c.frame_desc.seq = 9;
    c.frame_desc.width = 4080;
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &frame)); /* valid but wrong mode */
    c.frame_desc.width = 4096;
    CHECK(nuwa_live_source_begin(&src, &client, &a, &frame));
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &competing));
    CHECK(!nuwa_live_source_begin(&src, &client, &b, &competing));
    uint8_t y[64], uv[32], bgra[64];
    CHECK(nuwa_live_convert_raw10(&frame.desc, frame.data, frame.desc.size, NUWA_PIXFMT_420F, 8, 8, y, 8, uv, 8));
    CHECK(!nuwa_live_convert_raw10(&frame.desc, frame.data, frame.desc.size, NUWA_PIXFMT_BGRA, 4, 4, bgra, 1, NULL, 0));
    CHECK(nuwa_live_convert_raw10(&frame.desc, frame.data, frame.desc.size, NUWA_PIXFMT_BGRA, 4, 4, bgra, 16, NULL, 0));
    CHECK(y[0] == 255 && uv[0] == 128 && bgra[0] == 255 && frame.desc.seq == 9);
    CHECK(c.grab_calls == 3 && c.release_calls == 2);
    nuwa_live_source_end(&src, &client, &competing);
    CHECK(src.loan == &frame && c.release_calls == 2);
    nuwa_live_source_end(&src, &client, &frame);
    nuwa_live_source_end(&src, &client, &frame);
    CHECK(c.release_calls == 3 && c.released_seq == 9 && !frame.data);
    CHECK(!nuwa_live_still_complete(&q, firstTicket, 1, 1, 0)); /* preview alone */
    CHECK(!nuwa_live_still_begin(&q, secondTicket, 102)); /* not the FIFO head */
    CHECK(nuwa_live_still_begin(&q, firstTicket, 102));
    CHECK(!nuwa_live_still_complete(&q, secondTicket, 1, 1, 1));
    CHECK(nuwa_live_still_complete(&q, firstTicket, 1, 1, 1) == &a);
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &frame)); /* duplicate */
    c.frame_desc.seq = 8;
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &frame)); /* backwards */
    CHECK(nuwa_live_still_front(&q) == &b);
    c.frame_desc.seq = 12;
    CHECK(nuwa_live_source_begin(&src, &client, &a, &frame));
    nuwa_live_source_close(&src, &client, &b);
    CHECK(src.owner == &a);
    nuwa_live_source_close(&src, &client, &a);
    CHECK(!src.owner && c.stop_calls == 0 && !nuwa_live_source_open(&src, &client, &b, 1));
    nuwa_live_source_end(&src, &client, &frame);
    CHECK(c.stop_calls == 1 && c.release_calls == 6 && !src.stream_id);
    CHECK(nuwa_live_still_pop(&q) == &b && !nuwa_live_still_pop(&q));
    CHECK(nuwa_live_source_open(&src, &client, &a, 0));
    memset(&q, 0, sizeof(q)); /* restart can issue the same ticket again */
    CHECK(nuwa_live_still_push(&q, &b, 104) == firstTicket);
    CHECK(nuwa_live_still_begin(&q, firstTicket, 105));
    CHECK(!nuwa_live_still_complete(&q, firstTicket, 2, 1, 1)); /* late callback */
    CHECK(q.sending && nuwa_live_still_front(&q) == &b);
    c.frame_desc.seq = 1;
    CHECK(nuwa_live_source_begin(&src, &client, &a, &frame));
    nuwa_live_source_end(&src, &client, &frame);
    CHECK(nuwa_live_still_complete(&q, firstTicket, 2, 2, 1) == &b);
    nuwa_live_source_close(&src, &client, &a);
    CHECK(!nuwa_live_source_begin(&src, &client, &a, &frame));
    for (unsigned i = 0; i < NUWA_LIVE_STILL_LIMIT; ++i) CHECK(nuwa_live_still_push(&q, &a, 110));
    CHECK(!nuwa_live_still_push(&q, &b, 111));
    while (q.count) CHECK(nuwa_live_still_pop(&q) == &a);
    free(c.large);
}

static void test_live_still_deadlines(void) {
    NuwaLiveStills q = {0};
    const void *expired[NUWA_LIVE_STILL_LIMIT];
    int a = 1, b = 2;
    const uint64_t t0 = 1000, end = t0 + NUWA_LIVE_STILL_TIMEOUT_NS;
    CHECK(!nuwa_live_still_push(&q, NULL, t0) && !nuwa_live_still_push(&q, &a, 0));
    CHECK(!q.count && !nuwa_live_still_expire(&q, end, expired));

    /* No IRQ / no still sink: each request ages from its own enqueue time.
     * Even identical settings must not let an old conversion claim its successor. */
    const uint64_t old = nuwa_live_still_push(&q, &a, t0);
    const uint64_t fresh = nuwa_live_still_push(&q, &a, t0 + 100);
    CHECK(old && fresh && old != fresh);
    CHECK(!nuwa_live_still_expire(&q, end - 1, expired));
    CHECK(!nuwa_live_still_begin(&q, old, end)); /* expired during conversion */
    CHECK(nuwa_live_still_expire(&q, end, expired) == 1 && expired[0] == &a);
    CHECK(q.count == 1 && q.items[0].ticket == fresh && !q.items[1].settings);
    CHECK(!nuwa_live_still_begin(&q, old, end));
    CHECK(nuwa_live_still_begin(&q, fresh, end));
    CHECK(!nuwa_live_still_complete(&q, old, 1, 1, 1) && q.sending);
    CHECK(!nuwa_live_still_complete(&q, fresh, 1, 1, 0)); /* full photo buffer queue */
    CHECK(!q.sending && q.count == 1 && q.items[0].queued_ns == t0 + 100);
    CHECK(nuwa_live_still_begin(&q, fresh, end + 99));
    CHECK(!nuwa_live_still_begin(&q, fresh, end + 99));

    /* A reentrant shutter after the deadline must not cancel a send that
     * already started. A failed send subsequently expires without a retry. */
    CHECK(!nuwa_live_still_expire(&q, end + 100, expired));
    const uint64_t next = nuwa_live_still_push(&q, &b, end + 100);
    CHECK(next && q.count == 2);
    CHECK(!nuwa_live_still_complete(&q, fresh, 1, 1, 0));
    CHECK(nuwa_live_still_expire(&q, end + 101, expired) == 1 && expired[0] == &a);
    CHECK(nuwa_live_still_begin(&q, next, end + 102));
    CHECK(nuwa_live_still_complete(&q, next, 1, 1, 1) == &b);
    CHECK(!nuwa_live_still_complete(&q, next, 1, 1, 1) && !q.count);

    int burst[NUWA_LIVE_STILL_LIMIT] = {0};
    for (unsigned i = 0; i < NUWA_LIVE_STILL_LIMIT; ++i) CHECK(nuwa_live_still_push(&q, &burst[i], t0));
    CHECK(nuwa_live_still_expire(&q, end, expired) == NUWA_LIVE_STILL_LIMIT);
    for (unsigned i = 0; i < NUWA_LIVE_STILL_LIMIT; ++i) CHECK(expired[i] == &burst[i]);
    CHECK(!q.count && !nuwa_live_still_expire(&q, end, expired));
    CHECK(nuwa_live_still_push(&q, &a, end)); /* capacity immediately available */
    CHECK(nuwa_live_still_expire(&q, 0, expired) == 1 && expired[0] == &a);
    q.issued = UINT64_MAX;
    CHECK(nuwa_live_still_push(&q, &b, UINT64_MAX - 20) == 1);
    CHECK(!nuwa_live_still_expire(&q, UINT64_MAX, expired));
    CHECK(nuwa_live_still_expire(&q, 10, expired) == 1 && expired[0] == &b);

    /* STOP detaches the queue even if the callback has not returned. */
    const uint64_t sending = nuwa_live_still_push(&q, &a, 20);
    CHECK(nuwa_live_still_begin(&q, sending, 21));
    NuwaLiveStills cancelled = q;
    memset(&q, 0, sizeof(q));
    CHECK(nuwa_live_still_pop(&cancelled) == &a && !nuwa_live_still_pop(&cancelled));
    CHECK(!nuwa_live_still_complete(&q, sending, 1, 1, 1));
}

int main(void) {
    test_pattern_eval_and_bars();
    test_bgra_pattern_render();
    test_nv12_8_and_10();
    test_luma_formats();
    test_scaler_zoom_crop_mirror();
    test_raw_caps();
    test_all_formats_odd_dims_and_stride();
    test_timing_helpers();
    test_metadata_and_lenses();
    test_live_sensor_mapping();
    test_live_validation_and_flash();
    test_live_torch_state_and_unmap();
    test_live_raw10_convert();
    test_live_client_fake_ops();
    test_live_fanout();
    test_live_still_deadlines();
    printf("nuwa_camera_pattern_host: PASS (%d checks)\n", g_checks);
    return 0;
}
