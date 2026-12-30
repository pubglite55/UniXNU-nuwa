// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure-C procedural test-pattern engine + scaler/mirror/zoom mapper for the nuwa
// mock camera HAL (camera/NuwaIspCapture.m) and host tests.
//
// Layout of the virtual sensor canvas (normalized u,v in [0,1], v=0 is the top row):
//   0.00 <= v < 0.60 : SMPTE 75% color bars (7 bars: gray, yellow, cyan, green, magenta, red, blue)
//   0.60 <= v < 0.68 : grayscale ramp + moving vertical marker driven by frame_num mod 60
//   0.68 <= v < 0.78 : resolution checkerboard (left) + diagonal slant lines (right)
//   0.78 <= v < 1.00 : 24-bit MSB-first block code (frame_num[0..19], role[0..1], is_still, frame parity)
//   outside [0,1]    : neutral dark border (used when digital zoom < 1.0 reveals canvas edges)
//
// Output mapping (nuwa_pattern_make_map) maps each destination pixel to the virtual
// canvas using:
//   - optional normalized FinalCropRect (crop_x/crop_y/crop_w/crop_h);
//   - zoom = ZoomFactor * VideoScaleFactor (clamped [1/16, 16]);
//   - aspect-cover fit to the destination width/height (no geometric distortion);
//   - horizontal mirroring for front-camera previews/recordings.
//
// Kept as a pure C11 header with no libm dependency so host ASan+UBSan tests
// (package/tests/nuwa_camera_pattern_host.c) can verify every pixel format,
// stride/padding rule, odd dimension, 10-bit MSB alignment, 4:2:0/4:2:2 chroma
// sampling, Bayer phase and raw packing without an iOS SDK.
#ifndef NUWA_CAMERA_PATTERN_H
#define NUWA_CAMERA_PATTERN_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NuwaCameraFill.h"

enum {
    NUWA_LENS_BACK_WIDE = 0,
    NUWA_LENS_FRONT = 1,
    NUWA_LENS_BACK_TELE = 2,
    NUWA_LENS_BACK_ULTRA = 3,
};

enum {
    NUWA_BAYER_BGGR = 0,
    NUWA_BAYER_RGGB = 1,
    NUWA_BAYER_GRBG = 2,
    NUWA_BAYER_GBRG = 3,
};

typedef struct {
    uint32_t width;        /* destination buffer width in pixels */
    uint32_t height;       /* destination buffer height in pixels */
    uint32_t src_width;    /* virtual sensor canvas width (e.g. 4224) */
    uint32_t src_height;   /* virtual sensor canvas height (e.g. 3024) */
    double zoom;           /* ZoomFactor, 1.0 = nominal, 0.5 = simulated ultrawide */
    double scale_factor;   /* VideoScaleFactor, <=0 or 1.0 = nominal */
    double crop_x;         /* normalized FinalCropRect origin/width */
    double crop_y;
    double crop_w;
    double crop_h;
    int is_front;          /* 1 = horizontally mirror the crop window */
    int role;              /* NUWA_LENS_* */
    int prefer_709;        /* 1 = BT.709 matrix, 0 = BT.601 */
    int full_range;        /* 1 = full-range YCbCr, 0 = video-range (derived per pixfmt) */
    uint64_t frame_num;    /* drives moving marker + block code */
    int is_still;          /* encoded as one bit in the block code */
    uint32_t color_space;  /* FigCapture colorSpace enum (for matrix selection) */
} NuwaPatternConfig;

typedef struct {
    double x0;      /* normalized source x of destination u=0 */
    double x1;      /* normalized source x of destination u=1 (mirror already folded) */
    double y0;      /* normalized source y of destination v=0 */
    double y1;      /* normalized source y of destination v=1 */
    int mirror;     /* 1 if front mirroring folded into x0/x1 */
} NuwaPatternMap;

static inline int nuwa_camera_matrix_is_709(uint32_t pixfmt, int32_t width, int32_t height,
                                            int32_t color_space, int is_still) {
    const int is_wide_color = (color_space == 1 || color_space == 2 || color_space == 5);
    switch (pixfmt) {
        case NUWA_PIXFMT_420F:
            return 0;
        case NUWA_PIXFMT_420V: {
            const int32_t max_dim = (width > height) ? width : height;
            return (max_dim >= 960) ? 1 : 0;
        }
        case NUWA_PIXFMT_XF20:
        case NUWA_PIXFMT_X420:
            if (is_still) return 0;
            if (color_space == 3 || is_wide_color) return 1;
            return 0;
        case NUWA_PIXFMT_X422:
            return 1;
        default:
            return 0;
    }
}

static inline int nuwa_camera_pixfmt_is_full_range(uint32_t pixfmt) {
    return (pixfmt == NUWA_PIXFMT_420F || pixfmt == NUWA_PIXFMT_XF20) ? 1 : 0;
}

static inline int nuwa_pattern_raw_bayer_phase(uint32_t pixfmt) {
    switch (pixfmt) {
        case NUWA_PIXFMT_RGG4:
        case NUWA_PIXFMT_RGGB:
            return NUWA_BAYER_RGGB;
        case NUWA_PIXFMT_GRB4:
            return NUWA_BAYER_GRBG;
        case NUWA_PIXFMT_GBR4:
            return NUWA_BAYER_GBRG;
        case NUWA_PIXFMT_BGG4:
        case NUWA_PIXFMT_BP10:
        case NUWA_PIXFMT_BP12:
        case NUWA_PIXFMT_BP14:
        case NUWA_PIXFMT_BXC8:
        default:
            /* bxc8/packed mock phase assumed BGGR; D64 raw caps are mock-only. */
            return NUWA_BAYER_BGGR;
    }
}

static inline int nuwa_pattern_bayer_channel(int phase, uint32_t x, uint32_t y) {
    const uint32_t px = x & 1u;
    const uint32_t py = y & 1u;
    switch (phase) {
        case NUWA_BAYER_RGGB:
            if (py == 0u) return (px == 0u) ? 0 : 1;
            return (px == 0u) ? 1 : 2;
        case NUWA_BAYER_GRBG:
            if (py == 0u) return (px == 0u) ? 1 : 0;
            return (px == 0u) ? 2 : 1;
        case NUWA_BAYER_GBRG:
            if (py == 0u) return (px == 0u) ? 1 : 2;
            return (px == 0u) ? 0 : 1;
        case NUWA_BAYER_BGGR:
        default:
            if (py == 0u) return (px == 0u) ? 2 : 1;
            return (px == 0u) ? 1 : 0;
    }
}

static inline void nuwa_pattern_eval_rgb(const NuwaPatternConfig *cfg, double u, double v,
                                         uint8_t *r, uint8_t *g, uint8_t *b) {
    if (!(u >= 0.0 && u < 1.0 && v >= 0.0 && v < 1.0)) {
        *r = 24u;
        *g = 24u;
        *b = 28u;
        return;
    }
    if (v < 0.60) {
        static const uint8_t bars[7][3] = {
            { 191u, 191u, 191u }, /* 75% gray   */
            { 191u, 191u,   0u }, /* 75% yellow */
            {   0u, 191u, 191u }, /* 75% cyan   */
            {   0u, 191u,   0u }, /* 75% green  */
            { 191u,   0u, 191u }, /* 75% magenta*/
            { 191u,   0u,   0u }, /* 75% red    */
            {   0u,   0u, 191u }, /* 75% blue   */
        };
        int idx = (int)(u * 7.0);
        if (idx < 0) idx = 0;
        if (idx > 6) idx = 6;
        *r = bars[idx][0];
        *g = bars[idx][1];
        *b = bars[idx][2];
        return;
    }
    if (v < 0.68) {
        const double pos = ((double)(cfg->frame_num % 60u) / 60.0) * 0.90 + 0.05;
        double du = u - pos;
        if (du < 0.0) du = -du;
        if (du < 0.006) {
            *r = 255u;
            *g = 255u;
            *b = 255u;
            return;
        }
        if (du < 0.016) {
            *r = 0u;
            *g = 0u;
            *b = 0u;
            return;
        }
        const uint8_t ramp = (uint8_t)(u * 255.0);
        *r = ramp;
        *g = ramp;
        *b = ramp;
        return;
    }
    if (v < 0.78) {
        uint8_t c;
        if (u < 0.5) {
            const int cell = (int)(u * 64.0) + (int)((v - 0.68) / 0.10 * 48.0);
            c = (cell & 1) ? 235u : 16u;
        } else {
            const int stripe = (int)(u * 96.0) + (int)((v - 0.68) / 0.10 * 48.0);
            c = (stripe & 1) ? 235u : 16u;
        }
        *r = c;
        *g = c;
        *b = c;
        return;
    }
    /* Bottom band: 24-bit MSB-first block code over a dark background. */
    *r = 16u;
    *g = 16u;
    *b = 20u;
    if (u >= 0.02 && u < 0.98 && v >= 0.80 && v < 0.96) {
        uint32_t bits = (uint32_t)(cfg->frame_num & 0xFFFFFu);
        bits |= ((uint32_t)(cfg->role & 3)) << 20;
        bits |= (cfg->is_still ? 1u : 0u) << 22;
        bits |= ((uint32_t)(cfg->frame_num & 1u)) << 23;
        int cell = (int)((u - 0.02) / 0.96 * 24.0);
        if (cell < 0) cell = 0;
        if (cell > 23) cell = 23;
        const double cell_u0 = 0.02 + (double)cell * (0.96 / 24.0);
        const double cell_u1 = cell_u0 + (0.96 / 24.0);
        if (u >= cell_u0 + 0.004 && u < cell_u1 - 0.004) {
            const int bit_index = 23 - cell;
            const int bit = (int)((bits >> bit_index) & 1u);
            const uint8_t c = bit ? 235u : 50u;
            *r = c;
            *g = c;
            *b = c;
        }
    }
}

static inline void nuwa_pattern_make_map(const NuwaPatternConfig *cfg, NuwaPatternMap *map) {
    const uint32_t dst_w = cfg->width ? cfg->width : 1u;
    const uint32_t dst_h = cfg->height ? cfg->height : 1u;
    const double src_w = (double)(cfg->src_width ? cfg->src_width : dst_w);
    const double src_h = (double)(cfg->src_height ? cfg->src_height : dst_h);

    double bx = 0.0, by = 0.0, bw = 1.0, bh = 1.0;
    if (cfg->crop_w > 0.0 && cfg->crop_h > 0.0 &&
        cfg->crop_x >= 0.0 && cfg->crop_y >= 0.0 &&
        cfg->crop_x < 1.0 && cfg->crop_y < 1.0) {
        bx = cfg->crop_x;
        by = cfg->crop_y;
        bw = cfg->crop_w;
        bh = cfg->crop_h;
        if (bx + bw > 1.0) bw = 1.0 - bx;
        if (by + bh > 1.0) bh = 1.0 - by;
        if (!(bw > 0.0) || !(bh > 0.0)) {
            bx = 0.0;
            by = 0.0;
            bw = 1.0;
            bh = 1.0;
        }
    }

    double zoom = cfg->zoom > 0.0 ? cfg->zoom : 1.0;
    if (cfg->scale_factor > 0.0) zoom *= cfg->scale_factor;
    if (!(zoom >= 0.0625)) zoom = 0.0625;
    if (zoom > 16.0) zoom = 16.0;

    const double bw_px = bw * src_w;
    const double bh_px = bh * src_h;
    double cw_px = bw_px / zoom;
    double ch_px = bh_px / zoom;
    const double dst_aspect = (double)dst_w / (double)dst_h;
    const double crop_aspect = cw_px / ch_px;
    if (crop_aspect > dst_aspect) {
        cw_px = ch_px * dst_aspect;
    } else {
        ch_px = cw_px / dst_aspect;
    }
    const double cx_px = bx * src_w + (bw_px - cw_px) * 0.5;
    const double cy_px = by * src_h + (bh_px - ch_px) * 0.5;

    map->x0 = cx_px / src_w;
    map->x1 = (cx_px + cw_px) / src_w;
    map->y0 = cy_px / src_h;
    map->y1 = (cy_px + ch_px) / src_h;
    map->mirror = cfg->is_front ? 1 : 0;
}

static inline void nuwa_pattern_map_lookup(const NuwaPatternMap *map, double u, double v,
                                           double *su, double *sv) {
    const double uu = map->mirror ? (1.0 - u) : u;
    *su = map->x0 + uu * (map->x1 - map->x0);
    *sv = map->y0 + v * (map->y1 - map->y0);
}

static inline void nuwa_pattern_map_uv(const NuwaPatternConfig *cfg, double u, double v,
                                       double *su, double *sv) {
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    nuwa_pattern_map_lookup(&map, u, v, su, sv);
}

static inline void nuwa_pattern_map_to_src(const NuwaPatternConfig *cfg, uint32_t x, uint32_t y,
                                           double *su, double *sv) {
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u = ((double)x + 0.5) / (double)(cfg->width ? cfg->width : 1u);
    const double v = ((double)y + 0.5) / (double)(cfg->height ? cfg->height : 1u);
    nuwa_pattern_map_lookup(&map, u, v, su, sv);
}

/* ============================================================================
 * RGB -> YCbCr conversion (BT.601 / BT.709, full/video range, 8/10-bit MSB)
 * ============================================================================ */

static inline int nuwa_pattern_round_div(int num, int den) {
    return (num >= 0) ? (num + den / 2) / den : -((-num + den / 2) / den);
}

static inline int nuwa_pattern_clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Returns full-range-equivalent luma 0..255 and centered chroma 128+/-128. */
static inline void nuwa_pattern_rgb_to_ycc_full(uint8_t r, uint8_t g, uint8_t b,
                                                int prefer_709,
                                                int *yf, int *cbf, int *crf) {
    const int rr = (int)r, gg = (int)g, bb = (int)b;
    if (prefer_709) {
        *yf = (13933 * rr + 46871 * gg + 4732 * bb + 32768) >> 16;
        const int cb0 = (-7508 * rr - 25257 * gg + 32768 * bb + 32768) >> 16;
        const int cr0 = (32768 * rr - 29763 * gg - 3005 * bb + 32768) >> 16;
        *cbf = cb0 + 128;
        *crf = cr0 + 128;
    } else {
        *yf = (19595 * rr + 38470 * gg + 7471 * bb + 32768) >> 16;
        const int cb0 = (-11059 * rr - 21709 * gg + 32768 * bb + 32768) >> 16;
        const int cr0 = (32768 * rr - 27439 * gg - 5329 * bb + 32768) >> 16;
        *cbf = cb0 + 128;
        *crf = cr0 + 128;
    }
}

static inline uint8_t nuwa_pattern_y_8(int yf, int full_range) {
    if (full_range) return (uint8_t)nuwa_pattern_clamp_int(yf, 0, 255);
    const int yv = 16 + nuwa_pattern_round_div(yf * 219, 255);
    return (uint8_t)nuwa_pattern_clamp_int(yv, 16, 235);
}

static inline uint8_t nuwa_pattern_c_8(int cf, int full_range) {
    if (full_range) return (uint8_t)nuwa_pattern_clamp_int(cf, 0, 255);
    /* Video-range chroma is centered at 128 with 224 code values (16..240). */
    const int cv = 128 + nuwa_pattern_round_div((cf - 128) * 224, 255);
    return (uint8_t)nuwa_pattern_clamp_int(cv, 16, 240);
}

static inline uint16_t nuwa_pattern_y_10_msb(int yf, int full_range) {
    uint32_t v10;
    if (full_range) {
        v10 = (uint32_t)((yf * 1023 + 127) / 255);
        if (v10 > 1023u) v10 = 1023u;
    } else {
        const uint32_t y8v = (uint32_t)nuwa_pattern_y_8(yf, 0);
        v10 = y8v << 2; /* 16..235 -> 64..940 */
    }
    return (uint16_t)(v10 << 6); /* MSB-aligned in 16-bit container */
}

static inline uint16_t nuwa_pattern_c_10_msb(int cf, int full_range) {
    uint32_t v10;
    if (full_range) {
        /* Keep neutral chroma exactly 512 (0x8000 after <<6). */
        const int v = 512 + (cf - 128) * 4;
        v10 = (uint32_t)nuwa_pattern_clamp_int(v, 0, 1023);
    } else {
        const uint32_t c8v = (uint32_t)nuwa_pattern_c_8(cf, 0);
        v10 = c8v << 2;
    }
    return (uint16_t)(v10 << 6);
}

static inline void nuwa_pattern_eval_at(const NuwaPatternConfig *cfg, const NuwaPatternMap *map,
                                        double u, double v, uint8_t *r, uint8_t *g, uint8_t *b) {
    double su, sv;
    nuwa_pattern_map_lookup(map, u, v, &su, &sv);
    nuwa_pattern_eval_rgb(cfg, su, sv, r, g, b);
}

/* ============================================================================
 * Planar 8-bit NV12 (420f / 420v) and 10-bit biplanar (x420 / xf20 / x422)
 * ============================================================================ */

static inline void nuwa_pattern_render_nv12_8(uint8_t *y_plane, size_t y_stride,
                                              uint8_t *uv_plane, size_t uv_stride,
                                              uint32_t pixfmt, const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    const int full_range = (pixfmt == NUWA_PIXFMT_420F) ? 1 : 0;
    const int prefer_709 = cfg->prefer_709 ? 1 : 0;
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u_step = (map.x1 - map.x0) / (double)width;
    const double su_start = map.mirror ? (map.x1 - 0.5 * u_step) : (map.x0 + 0.5 * u_step);
    const double su_step = map.mirror ? -u_step : u_step;
    const double v_step = (map.y1 - map.y0) / (double)height;

    if (y_plane && y_stride >= (size_t)width) {
        for (uint32_t row = 0; row < height; ++row) {
            uint8_t *dst = y_plane + (size_t)row * y_stride;
            const double sv = map.y0 + ((double)row + 0.5) * v_step;
            double su = su_start;
            for (uint32_t col = 0; col < width; ++col, su += su_step) {
                uint8_t r, g, b;
                int yf, cbf, crf;
                nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
                nuwa_pattern_rgb_to_ycc_full(r, g, b, prefer_709, &yf, &cbf, &crf);
                dst[col] = nuwa_pattern_y_8(yf, full_range);
            }
        }
    }

    const uint32_t uv_h = (height + 1u) / 2u;
    const uint32_t uv_w = (width + 1u) & ~1u;
    if (uv_plane && uv_stride >= (size_t)uv_w) {
        for (uint32_t row = 0; row < uv_h; ++row) {
            uint8_t *dst = uv_plane + (size_t)row * uv_stride;
            double vn = ((double)(row * 2u) + 1.0) / (double)height;
            if (vn > 1.0 - 0.5 / (double)height) vn = 1.0 - 0.5 / (double)height;
            const double sv = map.y0 + vn * (map.y1 - map.y0);
            for (uint32_t col = 0; col < uv_w; col += 2u) {
                uint8_t r, g, b;
                int yf, cbf, crf;
                double cx = (double)col + 1.0;
                if (cx > (double)width - 0.5) cx = (double)width - 0.5;
                const double su = map.mirror ? (map.x1 - cx * u_step) : (map.x0 + cx * u_step);
                nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
                nuwa_pattern_rgb_to_ycc_full(r, g, b, prefer_709, &yf, &cbf, &crf);
                dst[col] = nuwa_pattern_c_8(cbf, full_range);
                dst[col + 1u] = nuwa_pattern_c_8(crf, full_range);
            }
        }
    }
}

static inline void nuwa_pattern_render_nv12_10(uint8_t *y_plane, size_t y_stride,
                                               uint8_t *uv_plane, size_t uv_stride,
                                               uint32_t pixfmt, const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    const int full_range = (pixfmt == NUWA_PIXFMT_XF20) ? 1 : 0;
    const int prefer_709 = cfg->prefer_709 ? 1 : 0;
    const uint32_t uv_h = (pixfmt == NUWA_PIXFMT_X422) ? height : ((height + 1u) / 2u);
    const uint32_t uv_w = (width + 1u) & ~1u;
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u_step = (map.x1 - map.x0) / (double)width;
    const double su_start = map.mirror ? (map.x1 - 0.5 * u_step) : (map.x0 + 0.5 * u_step);
    const double su_step = map.mirror ? -u_step : u_step;
    const double v_step = (map.y1 - map.y0) / (double)height;

    if (y_plane && y_stride >= (size_t)width * 2u) {
        for (uint32_t row = 0; row < height; ++row) {
            uint16_t *dst = (uint16_t *)(y_plane + (size_t)row * y_stride);
            const double sv = map.y0 + ((double)row + 0.5) * v_step;
            double su = su_start;
            for (uint32_t col = 0; col < width; ++col, su += su_step) {
                uint8_t r, g, b;
                int yf, cbf, crf;
                nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
                nuwa_pattern_rgb_to_ycc_full(r, g, b, prefer_709, &yf, &cbf, &crf);
                dst[col] = nuwa_pattern_y_10_msb(yf, full_range);
            }
        }
    }

    if (uv_plane && uv_stride >= (size_t)uv_w * 2u) {
        for (uint32_t row = 0; row < uv_h; ++row) {
            uint16_t *dst = (uint16_t *)(uv_plane + (size_t)row * uv_stride);
            double vn;
            if (pixfmt == NUWA_PIXFMT_X422) {
                vn = ((double)row + 0.5) / (double)height;
            } else {
                vn = ((double)(row * 2u) + 1.0) / (double)height;
                if (vn > 1.0 - 0.5 / (double)height) vn = 1.0 - 0.5 / (double)height;
            }
            const double sv = map.y0 + vn * (map.y1 - map.y0);
            for (uint32_t col = 0; col < uv_w; col += 2u) {
                uint8_t r, g, b;
                int yf, cbf, crf;
                double cx = (double)col + 1.0;
                if (cx > (double)width - 0.5) cx = (double)width - 0.5;
                const double su = map.mirror ? (map.x1 - cx * u_step) : (map.x0 + cx * u_step);
                nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
                nuwa_pattern_rgb_to_ycc_full(r, g, b, prefer_709, &yf, &cbf, &crf);
                dst[col] = nuwa_pattern_c_10_msb(cbf, full_range);
                dst[col + 1u] = nuwa_pattern_c_10_msb(crf, full_range);
            }
        }
    }
}

/* ============================================================================
 * Single-plane luma / BGRA
 * ============================================================================ */

static inline void nuwa_pattern_render_luma8(uint8_t *base, size_t stride,
                                             const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    if (!base || stride < (size_t)cfg->width) return;
    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u_step = (map.x1 - map.x0) / (double)width;
    const double su_start = map.mirror ? (map.x1 - 0.5 * u_step) : (map.x0 + 0.5 * u_step);
    const double su_step = map.mirror ? -u_step : u_step;
    const double v_step = (map.y1 - map.y0) / (double)height;
    for (uint32_t row = 0; row < height; ++row) {
        uint8_t *dst = base + (size_t)row * stride;
        const double sv = map.y0 + ((double)row + 0.5) * v_step;
        double su = su_start;
        for (uint32_t col = 0; col < width; ++col, su += su_step) {
            uint8_t r, g, b;
            int yf, cbf, crf;
            nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
            nuwa_pattern_rgb_to_ycc_full(r, g, b, cfg->prefer_709 ? 1 : 0, &yf, &cbf, &crf);
            dst[col] = nuwa_pattern_y_8(yf, 1);
        }
    }
}

static inline void nuwa_pattern_render_luma16(uint8_t *base, size_t stride,
                                              const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    if (!base || stride < (size_t)cfg->width * 2u) return;
    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u_step = (map.x1 - map.x0) / (double)width;
    const double su_start = map.mirror ? (map.x1 - 0.5 * u_step) : (map.x0 + 0.5 * u_step);
    const double su_step = map.mirror ? -u_step : u_step;
    const double v_step = (map.y1 - map.y0) / (double)height;
    for (uint32_t row = 0; row < height; ++row) {
        uint16_t *dst = (uint16_t *)(base + (size_t)row * stride);
        const double sv = map.y0 + ((double)row + 0.5) * v_step;
        double su = su_start;
        for (uint32_t col = 0; col < width; ++col, su += su_step) {
            uint8_t r, g, b;
            int yf, cbf, crf;
            nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
            nuwa_pattern_rgb_to_ycc_full(r, g, b, cfg->prefer_709 ? 1 : 0, &yf, &cbf, &crf);
            dst[col] = nuwa_pattern_y_10_msb(yf, 1);
        }
    }
}

static inline void nuwa_pattern_render_bgra(uint8_t *base, size_t stride,
                                            const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    if (!base || stride < (size_t)cfg->width * 4u) return;
    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);
    const double u_step = (map.x1 - map.x0) / (double)width;
    const double su_start = map.mirror ? (map.x1 - 0.5 * u_step) : (map.x0 + 0.5 * u_step);
    const double su_step = map.mirror ? -u_step : u_step;
    const double v_step = (map.y1 - map.y0) / (double)height;
    for (uint32_t row = 0; row < height; ++row) {
        uint32_t *dst = (uint32_t *)(base + (size_t)row * stride);
        const double sv = map.y0 + ((double)row + 0.5) * v_step;
        double su = su_start;
        for (uint32_t col = 0; col < width; ++col, su += su_step) {
            uint8_t r, g, b;
            nuwa_pattern_eval_rgb(cfg, su, sv, &r, &g, &b);
            dst[col] = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        }
    }
}

/* ============================================================================
 * Bayer raw test-pattern caps (bgg4/rgg4/grb4/gbr4/rggb/bxc8/bp10/bp12/bp14)
 * ============================================================================ */

static inline size_t nuwa_pattern_raw_row_bytes(uint32_t pixfmt, uint32_t width) {
    switch (pixfmt) {
        case NUWA_PIXFMT_BGG4:
        case NUWA_PIXFMT_RGG4:
        case NUWA_PIXFMT_GRB4:
        case NUWA_PIXFMT_GBR4:
            return (size_t)width * 2u;
        case NUWA_PIXFMT_RGGB:
        case NUWA_PIXFMT_BXC8:
            return (size_t)width;
        case NUWA_PIXFMT_BP10:
            return (size_t)((width + 3u) / 4u) * 5u;
        case NUWA_PIXFMT_BP12:
            return (size_t)((width + 1u) / 2u) * 3u;
        case NUWA_PIXFMT_BP14:
            return (size_t)((width + 3u) / 4u) * 7u;
        default:
            return 0u;
    }
}

/* CSI-2 RAW10: 4 pixels -> 5 bytes. */
static inline void nuwa_pattern_pack_raw10(const uint16_t p[4], uint8_t out[5]) {
    out[0] = (uint8_t)((p[0] >> 2) & 0xFFu);
    out[1] = (uint8_t)((p[1] >> 2) & 0xFFu);
    out[2] = (uint8_t)((p[2] >> 2) & 0xFFu);
    out[3] = (uint8_t)((p[3] >> 2) & 0xFFu);
    out[4] = (uint8_t)(((p[0] & 3u) << 0) | ((p[1] & 3u) << 2) |
                       ((p[2] & 3u) << 4) | ((p[3] & 3u) << 6));
}

/* CSI-2 RAW12: 2 pixels -> 3 bytes. */
static inline void nuwa_pattern_pack_raw12(uint16_t p0, uint16_t p1, uint8_t out[3]) {
    out[0] = (uint8_t)((p0 >> 4) & 0xFFu);
    out[1] = (uint8_t)((p1 >> 4) & 0xFFu);
    out[2] = (uint8_t)(((p0 & 0x0Fu) << 4) | (p1 & 0x0Fu));
}

/* CSI-2 RAW14: 4 pixels -> 7 bytes. */
static inline void nuwa_pattern_pack_raw14(const uint16_t p[4], uint8_t out[7]) {
    out[0] = (uint8_t)(p[0] & 0xFFu);
    out[1] = (uint8_t)(p[1] & 0xFFu);
    out[2] = (uint8_t)(p[2] & 0xFFu);
    out[3] = (uint8_t)(p[3] & 0xFFu);
    out[4] = (uint8_t)(((p[0] >> 8) & 0x3Fu) | (((p[1] >> 12) & 0x03u) << 6));
    out[5] = (uint8_t)(((p[1] >> 8) & 0x0Fu) | (((p[2] >> 10) & 0x0Fu) << 4));
    out[6] = (uint8_t)(((p[2] >> 8) & 0x03u) | (((p[3] >> 8) & 0x3Fu) << 2));
}

static inline uint32_t nuwa_pattern_sample_raw_channel(const NuwaPatternConfig *cfg,
                                                       const NuwaPatternMap *map,
                                                       uint32_t x, uint32_t y,
                                                       int phase, int bits) {
    uint8_t r, g, b;
    const double u = ((double)x + 0.5) / (double)cfg->width;
    const double v = ((double)y + 0.5) / (double)cfg->height;
    nuwa_pattern_eval_at(cfg, map, u, v, &r, &g, &b);
    const int ch = nuwa_pattern_bayer_channel(phase, x, y);
    const uint8_t c = (ch == 0) ? r : ((ch == 1) ? g : b);
    const uint32_t maxv = (1u << bits) - 1u;
    return ((uint32_t)c * maxv + 127u) / 255u;
}

static inline void nuwa_pattern_render_raw(uint8_t *base, size_t stride, uint32_t pixfmt,
                                           const NuwaPatternConfig *cfg) {
    if (!cfg || cfg->width == 0u || cfg->height == 0u) return;
    const size_t row_bytes = nuwa_pattern_raw_row_bytes(pixfmt, cfg->width);
    if (!base || row_bytes == 0u || stride < row_bytes) return;

    const uint32_t width = cfg->width;
    const uint32_t height = cfg->height;
    const int phase = nuwa_pattern_raw_bayer_phase(pixfmt);
    NuwaPatternMap map;
    nuwa_pattern_make_map(cfg, &map);

    for (uint32_t row = 0; row < height; ++row) {
        uint8_t *dst = base + (size_t)row * stride;
        uint16_t *dst16 = (uint16_t *)dst;
        for (uint32_t col = 0; col < width; ++col) {
            switch (pixfmt) {
                case NUWA_PIXFMT_BGG4:
                case NUWA_PIXFMT_RGG4:
                case NUWA_PIXFMT_GRB4:
                case NUWA_PIXFMT_GBR4: {
                    const uint32_t v14 = nuwa_pattern_sample_raw_channel(cfg, &map, col, row, phase, 14);
                    dst16[col] = (uint16_t)(v14 << 2); /* 14-bit MSB-aligned in 16-bit */
                    break;
                }
                case NUWA_PIXFMT_RGGB: {
                    dst[col] = (uint8_t)nuwa_pattern_sample_raw_channel(cfg, &map, col, row, phase, 8);
                    break;
                }
                case NUWA_PIXFMT_BXC8: {
                    /* Mock VersatileSenselArray10CompandedIn8: 10-bit linear compressed to 8 bits. */
                    const uint32_t v10 = nuwa_pattern_sample_raw_channel(cfg, &map, col, row, phase, 10);
                    const uint32_t c8 = (v10 * 255u + 511u) / 1023u;
                    dst[col] = (uint8_t)(c8 > 255u ? 255u : c8);
                    break;
                }
                default:
                    break;
            }
        }
        if (pixfmt == NUWA_PIXFMT_BP10) {
            for (uint32_t col = 0; col < width; col += 4u) {
                uint16_t p[4];
                for (uint32_t i = 0; i < 4u; ++i) {
                    const uint32_t x = col + i;
                    p[i] = (x < width)
                               ? (uint16_t)nuwa_pattern_sample_raw_channel(cfg, &map, x, row, phase, 10)
                               : 0u;
                }
                nuwa_pattern_pack_raw10(p, dst + (size_t)(col / 4u) * 5u);
            }
        } else if (pixfmt == NUWA_PIXFMT_BP12) {
            for (uint32_t col = 0; col < width; col += 2u) {
                const uint16_t p0 = (uint16_t)nuwa_pattern_sample_raw_channel(cfg, &map, col, row, phase, 12);
                const uint16_t p1 = (col + 1u < width)
                                        ? (uint16_t)nuwa_pattern_sample_raw_channel(cfg, &map, col + 1u, row, phase, 12)
                                        : 0u;
                nuwa_pattern_pack_raw12(p0, p1, dst + (size_t)(col / 2u) * 3u);
            }
        } else if (pixfmt == NUWA_PIXFMT_BP14) {
            for (uint32_t col = 0; col < width; col += 4u) {
                uint16_t p[4];
                for (uint32_t i = 0; i < 4u; ++i) {
                    const uint32_t x = col + i;
                    p[i] = (x < width)
                               ? (uint16_t)nuwa_pattern_sample_raw_channel(cfg, &map, x, row, phase, 14)
                               : 0u;
                }
                nuwa_pattern_pack_raw14(p, dst + (size_t)(col / 4u) * 7u);
            }
        }
    }
}

/* Returns 1 when pixfmt was rendered, 0 when unsupported (caller keeps fallback). */
static inline int nuwa_pattern_render_format(uint8_t *plane0, size_t stride0,
                                             uint8_t *plane1, size_t stride1,
                                             uint32_t pixfmt, const NuwaPatternConfig *cfg) {
    switch (pixfmt) {
        case NUWA_PIXFMT_420F:
        case NUWA_PIXFMT_420V:
            if (!plane1) return 0;
            nuwa_pattern_render_nv12_8(plane0, stride0, plane1, stride1, pixfmt, cfg);
            return 1;
        case NUWA_PIXFMT_X420:
        case NUWA_PIXFMT_XF20:
        case NUWA_PIXFMT_X422:
            if (!plane1) return 0;
            nuwa_pattern_render_nv12_10(plane0, stride0, plane1, stride1, pixfmt, cfg);
            return 1;
        case NUWA_PIXFMT_BGRA:
            nuwa_pattern_render_bgra(plane0, stride0, cfg);
            return 1;
        case NUWA_PIXFMT_L008:
            nuwa_pattern_render_luma8(plane0, stride0, cfg);
            return 1;
        case NUWA_PIXFMT_L016:
            nuwa_pattern_render_luma16(plane0, stride0, cfg);
            return 1;
        case NUWA_PIXFMT_BGG4:
        case NUWA_PIXFMT_RGG4:
        case NUWA_PIXFMT_GRB4:
        case NUWA_PIXFMT_GBR4:
        case NUWA_PIXFMT_RGGB:
        case NUWA_PIXFMT_BXC8:
        case NUWA_PIXFMT_BP10:
        case NUWA_PIXFMT_BP12:
        case NUWA_PIXFMT_BP14:
            nuwa_pattern_render_raw(plane0, stride0, pixfmt, cfg);
            return 1;
        default:
            return 0;
    }
}

#endif /* NUWA_CAMERA_PATTERN_H */
