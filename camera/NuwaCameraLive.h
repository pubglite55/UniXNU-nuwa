// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
// Pure-C live-frame / QcomCamera SM8550 UserClient adapter scaffolding for the
// nuwa camera HAL (camera/NuwaIspCapture.m) and host tests.
//
// Phase 2B kernel side is AppleH16CamInUserClient in package/NuwaCameraService.cpp.
// It probes SM8550 CAMSS and calls qcom_camera_phase2_open() on START_STREAM.
// Failed or stale grabs do not produce an image. All outputs for a single
// capture tick must finish reading the mapped RAW frame before RELEASE.
//
// This header also holds the 4-sensor D64 mapping (Wide/Front/Tele/Ultra),
// RAW10 packed Bayer -> NV12/YUY2/10-bit/BGRA conversion, and flash-mode /
// torch-level decision helpers so every contract is host-testable without an
// iOS SDK.
#ifndef NUWA_CAMERA_LIVE_H
#define NUWA_CAMERA_LIVE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "NuwaCameraFill.h"
#include "NuwaCameraPattern.h"

/* v2: seq counts completed IRQs, not GRAB calls. Reject a v1 producer. */
#define NUWA_LIVE_ABI_VERSION   2u
#define NUWA_LIVE_FRAME_MAGIC   0x4e4c5646u /* 'NLVF' */
#define NUWA_LIVE_MAX_SENSORS   4u
#define NUWA_LIVE_MAX_STREAMS   4u
#define NUWA_LIVE_MIN_DIM       16u
#define NUWA_LIVE_MAX_DIM       8192u
#define NUWA_LIVE_SENSOR_FPS    30u /* Mode 2; the output clock can be slower. */

/* kCVPixelFormatType_422YpCbCr8_yuvs ('yuvs'), packed YUY2 (4:2:2). */
#define NUWA_LIVE_PIXFMT_YUY2   0x79757673u

/* UserClient external method selectors (scalar/struct inputs as documented). */
enum {
    NUWA_LIVE_SEL_GET_INFO       = 0, /* struct out: NuwaLiveInfo */
    NUWA_LIVE_SEL_SET_POWER      = 1, /* scalar in: role, on */
    NUWA_LIVE_SEL_CONFIG_SENSOR  = 2, /* scalar in: role, sensor_id */
    NUWA_LIVE_SEL_START_STREAM   = 3, /* struct in/out: NuwaLiveStreamReq */
    NUWA_LIVE_SEL_STOP_STREAM    = 4, /* scalar in: stream_id */
    NUWA_LIVE_SEL_GRAB_FRAME     = 5, /* scalar in: stream_id; struct out: NuwaLiveFrameDesc */
    NUWA_LIVE_SEL_RELEASE_FRAME  = 6, /* struct in: NuwaLiveReleaseReq */
    NUWA_LIVE_SEL_SET_TORCH      = 7, /* scalar in: level_milli (0..1000) */
    NUWA_LIVE_SEL_TRIGGER_FLASH  = 8, /* scalar in: ms (0=200), level_milli (0=cancel) */
};

enum {
    NUWA_LIVE_FMT_RAW10 = 0x52415710u, /* packed MIPI RAW10: 4 pixels / 5 bytes */
};

enum {
    NUWA_LIVE_STREAM_FLAG_STILL = 1u << 0,
    NUWA_LIVE_STREAM_FLAG_HDR   = 1u << 1,
};

/* ============================================================================
 * 4-sensor SM8550 / nuwa device mapping (from nuwa-sm8550-camera-sensor.dtsi)
 * ============================================================================ */
typedef struct {
    int role;                /* NUWA_LENS_* */
    uint32_t sensor_id;      /* D64 logical port/sensor ID (0x0703 etc), NOT chip ID */
    const char *sensor_model;/* IMX989 / S5KJN1 / OV32C from nuwa DTS/evidence */
    uint32_t mclk_hz;        /* all 4 DT nodes request 19.2 MHz MCLK */
    const char *port_type;   /* FigCapture PortType string */
    uint32_t cci_core;       /* CCI master 0/1 */
    uint32_t cci_bus;        /* CCI bus within core 0/1 */
    uint32_t mclk_gpio;      /* TMM GPIO for MCLK */
    uint32_t reset_gpio;     /* TMM GPIO for reset */
    uint32_t csiphy;         /* CSIPHY core index */
} NuwaLiveSensorDesc;

/* 0x0703/0x0713/0x0772/0x0514 are D64 logical port IDs, not chip IDs.
 * All DT MCLK nodes request 19.2 MHz (sheng QcomCamera 24 MHz is not nuwa).
 * Front MCLK4 pinctrl-kalama selector 1 = cam_aon_mclk4 (selector 2 is
 * qdss_gpio2); wh1stl3 NuwaCamera.cpp func=2 is a suspected front probe 0000 cause. */
static inline const NuwaLiveSensorDesc *nuwa_live_sensor_table(void) {
    static const NuwaLiveSensorDesc kTable[NUWA_LIVE_MAX_SENSORS] = {
        /* role, D64 logical id, model, mclk_hz, port, cci_core, cci_bus, mclk, rst, csiphy */
        { NUWA_LENS_BACK_WIDE,  0x0703u, "IMX989", 19200000u, "PortTypeBack",           0u, 1u, 102u, 118u, 2u },
        { NUWA_LENS_FRONT,      0x0514u, "OV32C",  19200000u, "PortTypeFront",          1u, 1u, 104u, 120u, 4u },
        { NUWA_LENS_BACK_TELE,  0x0713u, "S5KJN1", 19200000u, "PortTypeBackTelephoto",  0u, 0u, 103u, 119u, 3u },
        { NUWA_LENS_BACK_ULTRA, 0x0772u, "S5KJN1", 19200000u, "PortTypeBackSuperWide",  1u, 0u, 101u, 117u, 5u },
    };
    return kTable;
}

static inline int nuwa_live_role_is_valid(int role) {
    return (role >= 0 && role < (int)NUWA_LIVE_MAX_SENSORS) ? 1 : 0;
}

static inline const NuwaLiveSensorDesc *nuwa_live_sensor_for_role(int role) {
    if (!nuwa_live_role_is_valid(role)) return NULL;
    return &nuwa_live_sensor_table()[role];
}

static inline const NuwaLiveSensorDesc *nuwa_live_sensor_for_id(uint32_t sensor_id) {
    if (sensor_id == 0u) return NULL;
    const NuwaLiveSensorDesc *t = nuwa_live_sensor_table();
    for (uint32_t i = 0; i < NUWA_LIVE_MAX_SENSORS; ++i) {
        if (t[i].sensor_id == sensor_id) return &t[i];
    }
    return NULL;
}

static inline const NuwaLiveSensorDesc *nuwa_live_sensor_for_port_type(const char *port_type) {
    if (!port_type) return NULL;
    const NuwaLiveSensorDesc *t = nuwa_live_sensor_table();
    for (uint32_t i = 0; i < NUWA_LIVE_MAX_SENSORS; ++i) {
        if (strcmp(t[i].port_type, port_type) == 0) return &t[i];
    }
    return NULL;
}

static inline int nuwa_live_role_for_stream(int is_front) {
    return is_front ? NUWA_LENS_FRONT : NUWA_LENS_BACK_WIDE;
}

/* ============================================================================
 * UserClient ABI structs and validation
 * ============================================================================ */
typedef struct {
    uint32_t abi_version;
    uint32_t sensor_count;
    uint32_t sensor_ids[NUWA_LIVE_MAX_SENSORS];
    uint32_t max_width;
    uint32_t max_height;
    uint32_t max_fps;
    uint32_t ring_bytes;
} NuwaLiveInfo;

typedef struct {
    uint32_t role;
    uint32_t sensor_id;
    uint32_t stream_id;     /* nonzero client ID, echoed by START_STREAM */
    uint32_t width;         /* RAW sensor width (even, 32..8192) */
    uint32_t height;        /* RAW sensor height (even, 32..8192) */
    uint32_t pixel_format;  /* NUWA_LIVE_FMT_RAW10 */
    uint32_t fps;
    uint32_t flags;
} NuwaLiveStreamReq;

typedef struct {
    uint32_t magic;
    uint32_t abi_version;
    uint32_t role;
    uint32_t sensor_id;
    uint32_t stream_id;
    uint32_t width;
    uint32_t height;
    uint32_t stride;        /* RAW10 bytes per row */
    uint64_t dma_offset;    /* offset in mapped DMA ring */
    uint64_t size;          /* payload size in ring */
    uint64_t seq;
    int64_t pts_ns;
    uint32_t pixel_format;
    uint32_t bayer_phase;   /* NUWA_BAYER_* */
} NuwaLiveFrameDesc;

typedef struct {
    uint32_t stream_id;
    uint32_t reserved;
    uint64_t seq;
} NuwaLiveReleaseReq;

static inline uint32_t nuwa_live_raw10_row_bytes(uint32_t width) {
    return ((width + 3u) / 4u) * 5u;
}

static inline uint32_t nuwa_live_stream_id(uint32_t role, uint32_t output_idx) {
    return 0x100u | ((role & 0xffu) << 4u) | (output_idx & 0x0fu);
}

static inline uint32_t nuwa_live_ring_slot(uint64_t seq, uint32_t ring_slots) {
    if (ring_slots == 0u) return 0u;
    return (uint32_t)(seq % (uint64_t)ring_slots);
}

static inline int nuwa_live_info_valid(const NuwaLiveInfo *info) {
    if (!info) return 0;
    if (info->abi_version != NUWA_LIVE_ABI_VERSION) return 0;
    if (info->sensor_count == 0u || info->sensor_count > NUWA_LIVE_MAX_SENSORS) return 0;
    if (info->max_width < NUWA_LIVE_MIN_DIM || info->max_width > NUWA_LIVE_MAX_DIM) return 0;
    if (info->max_height < NUWA_LIVE_MIN_DIM || info->max_height > NUWA_LIVE_MAX_DIM) return 0;
    if (info->max_fps < 1u || info->max_fps > 240u) return 0;
    if (info->ring_bytes < 1024u) return 0;
    for (uint32_t i = 0; i < info->sensor_count; ++i) {
        if (info->sensor_ids[i] == 0u) return 0;
        for (uint32_t j = 0; j < i; ++j) {
            if (info->sensor_ids[i] == info->sensor_ids[j]) return 0;
        }
    }
    return 1;
}

static inline int nuwa_live_stream_req_valid(const NuwaLiveStreamReq *req) {
    if (!req) return 0;
    if (!nuwa_live_role_is_valid((int)req->role)) return 0;
    const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role((int)req->role);
    if (!d || req->sensor_id != d->sensor_id) return 0;
    if (req->stream_id == 0u) return 0;
    if (req->width < NUWA_LIVE_MIN_DIM * 2u || req->width > NUWA_LIVE_MAX_DIM) return 0;
    if (req->height < NUWA_LIVE_MIN_DIM * 2u || req->height > NUWA_LIVE_MAX_DIM) return 0;
    if ((req->width & 1u) || (req->height & 1u)) return 0;
    if (req->pixel_format != NUWA_LIVE_FMT_RAW10) return 0;
    if (req->fps < 1u || req->fps > 240u) return 0;
    return 1;
}

static inline int nuwa_live_frame_fields_valid(const NuwaLiveFrameDesc *desc) {
    if (!desc) return 0;
    if (desc->magic != NUWA_LIVE_FRAME_MAGIC) return 0;
    if (desc->abi_version != NUWA_LIVE_ABI_VERSION) return 0;
    if (!nuwa_live_role_is_valid((int)desc->role)) return 0;
    const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role((int)desc->role);
    if (!d || desc->sensor_id != d->sensor_id) return 0;
    if (desc->stream_id == 0u) return 0;
    if (desc->width < NUWA_LIVE_MIN_DIM || desc->width > NUWA_LIVE_MAX_DIM) return 0;
    if (desc->height < NUWA_LIVE_MIN_DIM || desc->height > NUWA_LIVE_MAX_DIM) return 0;
    if ((desc->width & 1u) || (desc->height & 1u)) return 0;
    if (desc->pixel_format != NUWA_LIVE_FMT_RAW10) return 0;
    if (desc->bayer_phase > (uint32_t)NUWA_BAYER_GBRG) return 0;
    if (desc->stride < nuwa_live_raw10_row_bytes(desc->width)) return 0;
    const uint64_t min_size = (uint64_t)desc->stride * (uint64_t)desc->height;
    if (desc->size < min_size) return 0;
    return 1;
}

/* Descriptor must fit inside the mapped DMA ring (offset + size <= dma_size). */
static inline int nuwa_live_frame_desc_valid(const NuwaLiveFrameDesc *desc, size_t dma_size) {
    if (!nuwa_live_frame_fields_valid(desc)) return 0;
    if (dma_size == 0u) return 0;
    const uint64_t ring = (uint64_t)dma_size;
    if (desc->dma_offset > ring) return 0;
    if (desc->size > ring - desc->dma_offset) return 0;
    return 1;
}

/* Payload pointer/size must cover stride * height RAW10 bytes. */
static inline int nuwa_live_frame_payload_valid(const NuwaLiveFrameDesc *desc, size_t payload_bytes) {
    if (!nuwa_live_frame_fields_valid(desc)) return 0;
    const uint64_t min_size = (uint64_t)desc->stride * (uint64_t)desc->height;
    return (payload_bytes >= min_size) ? 1 : 0;
}

/* ============================================================================
 * Packed MIPI RAW10 (4 pixels in 5 bytes) -> 8/10-bit YCbCr output helpers
 * ============================================================================ */
static inline uint16_t nuwa_live_raw10_get(const uint8_t *row, uint32_t x) {
    const uint8_t *g = row + (size_t)(x / 4u) * 5u;
    const uint32_t lane = x & 3u;
    const uint32_t hi = (uint32_t)g[4] >> (lane * 2u);
    return (uint16_t)(((uint32_t)g[lane] << 2) | (hi & 3u));
}

static inline void nuwa_live_raw10_unpack4(const uint8_t *grp, uint16_t out[4]) {
    const uint32_t hi = grp[4];
    out[0] = (uint16_t)(((uint32_t)grp[0] << 2) | ((hi >> 0u) & 3u));
    out[1] = (uint16_t)(((uint32_t)grp[1] << 2) | ((hi >> 2u) & 3u));
    out[2] = (uint16_t)(((uint32_t)grp[2] << 2) | ((hi >> 4u) & 3u));
    out[3] = (uint16_t)(((uint32_t)grp[3] << 2) | ((hi >> 6u) & 3u));
}

static inline uint32_t nuwa_live_scale_coord(uint32_t dst_px, uint32_t src_len, uint32_t dst_len) {
    uint32_t v = (uint32_t)(((uint64_t)dst_px * (uint64_t)src_len) / (uint64_t)dst_len);
    if (v >= src_len) v = src_len - 1u;
    return v;
}

/* 2x2 Bayer cell averages: ch0=R, ch1=G (both greens), ch2=B. */
static inline void nuwa_live_bayer_sample_rgb10(const NuwaLiveFrameDesc *desc, const uint8_t *src,
                                                uint32_t sx, uint32_t sy,
                                                uint32_t *r, uint32_t *g, uint32_t *b) {
    uint32_t bx = sx & ~1u;
    uint32_t by = sy & ~1u;
    if (bx + 1u >= desc->width) bx = desc->width - 2u;
    if (by + 1u >= desc->height) by = desc->height - 2u;
    const uint8_t *row0 = src + (size_t)by * (size_t)desc->stride;
    const uint8_t *row1 = src + (size_t)(by + 1u) * (size_t)desc->stride;
    const uint16_t p[4] = {
        nuwa_live_raw10_get(row0, bx),
        nuwa_live_raw10_get(row0, bx + 1u),
        nuwa_live_raw10_get(row1, bx),
        nuwa_live_raw10_get(row1, bx + 1u),
    };
    static const uint8_t dx[4] = { 0u, 1u, 0u, 1u };
    static const uint8_t dy[4] = { 0u, 0u, 1u, 1u };
    uint32_t sum[3] = { 0u, 0u, 0u };
    uint32_t cnt[3] = { 0u, 0u, 0u };
    const int phase = (int)desc->bayer_phase;
    for (int i = 0; i < 4; ++i) {
        const int ch = nuwa_pattern_bayer_channel(phase, dx[i], dy[i]);
        sum[ch] += p[i];
        cnt[ch]++;
    }
    *r = sum[0] / cnt[0];
    *g = sum[1] / cnt[1];
    *b = sum[2] / cnt[2];
}

static inline uint8_t nuwa_live_10bit_to_u8(uint32_t v10) {
    if (v10 > 1023u) v10 = 1023u;
    return (uint8_t)((v10 * 255u + 511u) / 1023u);
}

static inline void nuwa_live_rgb8_to_ycc(uint32_t r, uint32_t g, uint32_t b, int full_range,
                                         uint8_t *y_out, uint8_t *cb_out, uint8_t *cr_out) {
    int32_t y, cb, cr;
    if (full_range) {
        y = (77 * (int32_t)r + 150 * (int32_t)g + 29 * (int32_t)b + 128) >> 8;
        cb = ((-43 * (int32_t)r - 85 * (int32_t)g + 128 * (int32_t)b + 128) >> 8) + 128;
        cr = ((128 * (int32_t)r - 107 * (int32_t)g - 21 * (int32_t)b + 128) >> 8) + 128;
    } else {
        y = ((66 * (int32_t)r + 129 * (int32_t)g + 25 * (int32_t)b + 128) >> 8) + 16;
        cb = ((-38 * (int32_t)r - 74 * (int32_t)g + 112 * (int32_t)b + 128) >> 8) + 128;
        cr = ((112 * (int32_t)r - 94 * (int32_t)g - 18 * (int32_t)b + 128) >> 8) + 128;
    }
    if (y < 0) y = 0; else if (y > 255) y = 255;
    if (cb < 0) cb = 0; else if (cb > 255) cb = 255;
    if (cr < 0) cr = 0; else if (cr > 255) cr = 255;
    *y_out = (uint8_t)y;
    *cb_out = (uint8_t)cb;
    *cr_out = (uint8_t)cr;
}

static inline void nuwa_live_pixel_rgb8(const NuwaLiveFrameDesc *desc, const uint8_t *src,
                                        uint32_t dx, uint32_t dy, uint32_t dst_w, uint32_t dst_h,
                                        uint8_t *r8, uint8_t *g8, uint8_t *b8) {
    const uint32_t sx = nuwa_live_scale_coord(dx, desc->width, dst_w);
    const uint32_t sy = nuwa_live_scale_coord(dy, desc->height, dst_h);
    uint32_t r = 0, g = 0, b = 0;
    nuwa_live_bayer_sample_rgb10(desc, src, sx, sy, &r, &g, &b);
    *r8 = nuwa_live_10bit_to_u8(r);
    *g8 = nuwa_live_10bit_to_u8(g);
    *b8 = nuwa_live_10bit_to_u8(b);
}

/* 8-bit full/video YCbCr -> MSB-aligned 16-bit 10-bit sample (low 6 bits zero). */
static inline uint16_t nuwa_live_y10_msb(int full_range, int is_chroma, uint32_t v8) {
    uint32_t v10;
    if (full_range) {
        if (is_chroma) {
            /* Full-range neutral chroma stays centered: 128 -> 512 (0x8000 MSB). */
            if (v8 <= 128u) {
                v10 = (v8 * 512u + 64u) / 128u;
            } else {
                v10 = 512u + ((v8 - 128u) * 511u + 63u) / 127u;
            }
        } else {
            v10 = (v8 * 1023u + 127u) / 255u;
        }
    } else if (is_chroma) {
        if (v8 < 16u) v8 = 16u;
        if (v8 > 240u) v8 = 240u;
        v10 = 64u + ((v8 - 16u) * 896u + 111u) / 224u;
    } else {
        if (v8 < 16u) v8 = 16u;
        if (v8 > 235u) v8 = 235u;
        v10 = 64u + ((v8 - 16u) * 876u + 109u) / 219u;
    }
    if (v10 > 1023u) v10 = 1023u;
    return (uint16_t)(v10 << 6);
}

static inline int nuwa_live_format_supported(uint32_t dst_fmt) {
    switch (dst_fmt) {
        case NUWA_PIXFMT_420F:
        case NUWA_PIXFMT_420V:
        case NUWA_LIVE_PIXFMT_YUY2:
        case NUWA_PIXFMT_X420:
        case NUWA_PIXFMT_XF20:
        case NUWA_PIXFMT_X422:
        case NUWA_PIXFMT_BGRA:
            return 1;
        default:
            return 0;
    }
}

static inline int nuwa_live_convert_validate(const NuwaLiveFrameDesc *desc, const uint8_t *src,
                                             size_t src_bytes, uint32_t dst_fmt,
                                             uint32_t dst_w, uint32_t dst_h,
                                             const uint8_t *plane0, size_t stride0,
                                             const uint8_t *plane1, size_t stride1) {
    if (!src || !desc) return 0;
    if (!nuwa_live_frame_payload_valid(desc, src_bytes)) return 0;
    if (!plane0 || dst_w < 2u || dst_h < 2u) return 0;
    if (dst_w > NUWA_LIVE_MAX_DIM || dst_h > NUWA_LIVE_MAX_DIM) return 0;
    const size_t uv_w = (size_t)((dst_w + 1u) & ~1u);
    switch (dst_fmt) {
        case NUWA_PIXFMT_420F:
        case NUWA_PIXFMT_420V:
            if (!plane1 || stride0 < dst_w || stride1 < uv_w) return 0;
            return 1;
        case NUWA_PIXFMT_X420:
        case NUWA_PIXFMT_XF20:
        case NUWA_PIXFMT_X422:
            if (!plane1 || stride0 < (size_t)dst_w * 2u || stride1 < uv_w * 2u) return 0;
            if (((uintptr_t)plane0 | (uintptr_t)plane1 | stride0 | stride1) & 1u) return 0;
            return 1;
        case NUWA_LIVE_PIXFMT_YUY2:
            if (stride0 < uv_w * 2u) return 0;
            return 1;
        case NUWA_PIXFMT_BGRA:
            if (stride0 < (size_t)dst_w * 4u) return 0;
            return 1;
        default:
            return 0;
    }
}

static inline int nuwa_live_convert_raw10(const NuwaLiveFrameDesc *desc, const uint8_t *src, size_t src_bytes,
                                          uint32_t dst_fmt, uint32_t dst_w, uint32_t dst_h,
                                          uint8_t *plane0, size_t stride0,
                                          uint8_t *plane1, size_t stride1) {
    if (!nuwa_live_convert_validate(desc, src, src_bytes, dst_fmt, dst_w, dst_h,
                                    plane0, stride0, plane1, stride1)) {
        return 0;
    }
    const int full_range = (dst_fmt == NUWA_PIXFMT_420F || dst_fmt == NUWA_PIXFMT_XF20) ? 1 : 0;
    const uint32_t uv_w = (dst_w + 1u) & ~1u;

    if (dst_fmt == NUWA_PIXFMT_BGRA) {
        for (uint32_t dy = 0; dy < dst_h; ++dy) {
            uint8_t *out = plane0 + (size_t)dy * stride0;
            for (uint32_t dx = 0; dx < dst_w; ++dx) {
                uint8_t r = 0, g = 0, b = 0;
                nuwa_live_pixel_rgb8(desc, src, dx, dy, dst_w, dst_h, &r, &g, &b);
                out[dx * 4u + 0u] = b;
                out[dx * 4u + 1u] = g;
                out[dx * 4u + 2u] = r;
                out[dx * 4u + 3u] = 255u;
            }
        }
        return 1;
    }

    if (dst_fmt == NUWA_LIVE_PIXFMT_YUY2) {
        for (uint32_t dy = 0; dy < dst_h; ++dy) {
            uint8_t *out = plane0 + (size_t)dy * stride0;
            for (uint32_t dx = 0; dx < dst_w; dx += 2u) {
                const uint32_t cx = (dx + 1u < dst_w) ? (dx + 1u) : dx;
                uint8_t r0 = 0, g0 = 0, b0 = 0, r1 = 0, g1 = 0, b1 = 0;
                uint8_t y0 = 0, u0 = 0, v0 = 0, y1 = 0, u1 = 0, v1 = 0;
                nuwa_live_pixel_rgb8(desc, src, dx, dy, dst_w, dst_h, &r0, &g0, &b0);
                nuwa_live_pixel_rgb8(desc, src, cx, dy, dst_w, dst_h, &r1, &g1, &b1);
                nuwa_live_rgb8_to_ycc(r0, g0, b0, 0, &y0, &u0, &v0);
                nuwa_live_rgb8_to_ycc(r1, g1, b1, 0, &y1, &u1, &v1);
                const uint8_t u_avg = (uint8_t)(((uint32_t)u0 + (uint32_t)u1 + 1u) >> 1);
                const uint8_t v_avg = (uint8_t)(((uint32_t)v0 + (uint32_t)v1 + 1u) >> 1);
                out[(size_t)dx * 2u + 0u] = y0;
                out[(size_t)dx * 2u + 1u] = u_avg;
                out[(size_t)dx * 2u + 2u] = y1;
                out[(size_t)dx * 2u + 3u] = v_avg;
            }
        }
        return 1;
    }

    const int is_10bit = nuwa_camera_is_10bit_biplanar(dst_fmt);

    if (!is_10bit) {
        for (uint32_t dy = 0; dy < dst_h; ++dy) {
            uint8_t *yrow = plane0 + (size_t)dy * stride0;
            for (uint32_t dx = 0; dx < dst_w; ++dx) {
                uint8_t r = 0, g = 0, b = 0, y = 0, cb = 0, cr = 0;
                nuwa_live_pixel_rgb8(desc, src, dx, dy, dst_w, dst_h, &r, &g, &b);
                nuwa_live_rgb8_to_ycc(r, g, b, full_range, &y, &cb, &cr);
                yrow[dx] = y;
            }
        }
    } else {
        for (uint32_t dy = 0; dy < dst_h; ++dy) {
            uint16_t *yrow = (uint16_t *)(plane0 + (size_t)dy * stride0);
            for (uint32_t dx = 0; dx < dst_w; ++dx) {
                uint8_t r = 0, g = 0, b = 0, y = 0, cb = 0, cr = 0;
                nuwa_live_pixel_rgb8(desc, src, dx, dy, dst_w, dst_h, &r, &g, &b);
                nuwa_live_rgb8_to_ycc(r, g, b, full_range, &y, &cb, &cr);
                yrow[dx] = nuwa_live_y10_msb(full_range, 0, y);
            }
        }
    }

    const int is_422 = (dst_fmt == NUWA_PIXFMT_X422);
    const uint32_t uv_rows = (is_10bit && is_422) ? dst_h : ((dst_h + 1u) / 2u);
    for (uint32_t ur = 0; ur < uv_rows; ++ur) {
        const uint32_t dy = (is_10bit && is_422) ? ur : (ur * 2u);
        const uint32_t cy = (dy + 1u < dst_h) ? (dy + 1u) : dy;
        uint8_t *uv8 = is_10bit ? NULL : (plane1 + (size_t)ur * stride1);
        uint16_t *uv16 = is_10bit ? (uint16_t *)(plane1 + (size_t)ur * stride1) : NULL;
        const uint32_t uv_h_actual = is_10bit ? uv_rows : ((dst_h + 1u) / 2u);
        (void)uv_h_actual;
        for (uint32_t pi = 0; pi < uv_w / 2u; ++pi) {
            const uint32_t dx = pi * 2u;
            const uint32_t cx = (dx + 1u < dst_w) ? (dx + 1u) : dx;
            uint8_t r = 0, g = 0, b = 0, y = 0, cb = 0, cr = 0;
            nuwa_live_pixel_rgb8(desc, src, cx, (is_10bit && is_422) ? dy : cy,
                                 dst_w, dst_h, &r, &g, &b);
            nuwa_live_rgb8_to_ycc(r, g, b, full_range, &y, &cb, &cr);
            (void)y;
            if (is_10bit) {
                uv16[dx] = nuwa_live_y10_msb(full_range, 1, cb);
                uv16[dx + 1u] = nuwa_live_y10_msb(full_range, 1, cr);
            } else {
                uv8[dx] = cb;
                uv8[dx + 1u] = cr;
            }
        }
    }
    return 1;
}

/* ============================================================================
 * FlashMode / TorchLevel -> IOKit fuxi-torch-level (0..1000) decision helpers
 * ============================================================================ */
typedef struct {
    int flash_on;          /* FlashMode "On"/"Auto" requests flash torch */
    int force_off;         /* front sensor, unsupported, or ForceFlashOff */
    int torch_requested;   /* explicit TorchLevel > 0 */
    uint32_t level_milli;  /* 0..1000 passed to fuxi-torch-level */
} NuwaLiveFlashDecision;

static inline int nuwa_live_ascii_ieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = *a;
        char cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static inline uint32_t nuwa_live_torch_clamp_milli(int64_t milli) {
    if (milli <= 0) return 0u;
    if (milli > 1000) return 1000u;
    return (uint32_t)milli;
}

/* TorchLevel is usually an AVCaptureDevice float fraction 0.0..1.0. */
static inline uint32_t nuwa_live_torch_milli_from_fraction(double fraction) {
    if (!(fraction > 0.0)) return 0u;
    if (fraction >= 1.0) return 1000u;
    uint32_t milli = (uint32_t)(fraction * 1000.0 + 0.5);
    if (milli == 0u) milli = 1u;
    if (milli > 1000u) milli = 1000u;
    return milli;
}

static inline NuwaLiveFlashDecision nuwa_live_flash_decide(const char *flash_mode,
                                                            uint32_t torch_level_milli,
                                                            int is_front, int torch_supported) {
    NuwaLiveFlashDecision d;
    memset(&d, 0, sizeof(d));
    if (is_front || !torch_supported) {
        d.force_off = 1;
        return d;
    }
    if (flash_mode && nuwa_live_ascii_ieq(flash_mode, "ForceFlashOff")) {
        d.force_off = 1;
        return d;
    }
    if (torch_level_milli > 0u) {
        d.torch_requested = 1;
        d.level_milli = nuwa_live_torch_clamp_milli((int64_t)torch_level_milli);
        return d;
    }
    if (flash_mode &&
        (nuwa_live_ascii_ieq(flash_mode, "On") || nuwa_live_ascii_ieq(flash_mode, "Auto"))) {
        /* Photo FlashMode intent only: never hold the LED at 500 mA in normal
         * preview; hardware torch output is driven solely by explicit TorchLevel > 0
         * (or a future capture-time preflash sequence). */
        d.flash_on = 1;
        d.level_milli = 0u;
    }
    return d;
}

typedef struct {
    uint32_t desired_milli;
    uint32_t applied_milli;
    uint32_t generation;
    int invalidated;
} NuwaLiveTorchSnapshot;

typedef struct {
    uint32_t target_milli;
    uint32_t generation;
    int was_invalidated;
    int needs_apply;
} NuwaLiveTorchPlan;

static inline NuwaLiveTorchPlan nuwa_live_torch_plan(const NuwaLiveTorchSnapshot *s) {
    NuwaLiveTorchPlan p;
    memset(&p, 0, sizeof(p));
    if (!s) return p;
    p.generation = s->generation;
    p.was_invalidated = s->invalidated ? 1 : 0;
    p.target_milli = p.was_invalidated ? 0u : s->desired_milli;
    if (p.target_milli > 1000u) p.target_milli = 1000u;
    p.needs_apply = (p.target_milli != s->applied_milli) ? 1 : 0;
    return p;
}

static inline int nuwa_live_torch_superseded(const NuwaLiveTorchSnapshot *now, const NuwaLiveTorchPlan *plan) {
    if (!now || !plan) return 0;
    if (now->generation != plan->generation ||
        (now->invalidated ? 1 : 0) != plan->was_invalidated) return 1;
    const NuwaLiveTorchPlan fresh = nuwa_live_torch_plan(now);
    return (fresh.target_milli != plan->target_milli) ? 1 : 0;
}

static inline uint32_t nuwa_live_torch_commit(NuwaLiveTorchSnapshot *s, uint32_t applied_milli, int hw_ok) {
    if (!s) return 0u;
    if (hw_ok) s->applied_milli = applied_milli;
    return s->applied_milli;
}

/* True when IOConnectMapMemory64 succeeded but returned a smaller ring than
 * requested, so the mapping must be unmapped before closing the connection. */
static inline int nuwa_live_map_result_needs_unmap(int kr, uint64_t addr,
                                                   uint64_t got_size, uint32_t needed_size) {
    return (kr == 0 && addr != 0u && got_size < (uint64_t)needed_size) ? 1 : 0;
}

static inline void nuwa_live_sensor_dims(int role, uint32_t *width, uint32_t *height) {
    uint32_t w = 0, h = 0;
    switch (role) {
    case NUWA_LENS_BACK_WIDE: w = 4096; h = 2304; break;
    case NUWA_LENS_FRONT: w = 3264; h = 1836; break;
    case NUWA_LENS_BACK_TELE:
    case NUWA_LENS_BACK_ULTRA: w = 4080; h = 2296; break;
    }
    if (width) *width = w;
    if (height) *height = h;
}

/* Bounded backoff for lazy live UserClient re-probing in NuwaIspCapture.m:
 * retry while the kernel service/UserClient may still be registering, then
 * drop frames until the next stream start once exhausted. */
#define NUWA_LIVE_PROBE_MAX_ATTEMPTS 16u
static inline uint64_t nuwa_live_reprobe_delay_ms(uint32_t failures) {
    if (failures == 0u) return 250u;
    uint32_t shift = failures - 1u;
    if (shift > 5u) shift = 5u; /* 250 ms << 5 = 8000 ms cap */
    const uint64_t delay = (uint64_t)250u << shift;
    return (delay > 8000u) ? 8000u : delay;
}

/* ============================================================================
 * Host-testable UserClient adapter ops table + client state machine.
 * camera/NuwaIspCapture.m supplies an IOKit-backed ops table; host tests supply
 * a fake DMA ring ops table.
 * ============================================================================ */
typedef struct {
    void *ctx;
    int (*get_info)(void *ctx, NuwaLiveInfo *out);
    int (*set_power)(void *ctx, uint32_t role, int on);
    int (*start_stream)(void *ctx, NuwaLiveStreamReq *req);
    int (*stop_stream)(void *ctx, uint32_t stream_id);
    int (*grab_frame)(void *ctx, uint32_t stream_id, NuwaLiveFrameDesc *desc_out,
                      const uint8_t **data_out, size_t *bytes_out);
    int (*release_frame)(void *ctx, uint32_t stream_id, uint64_t seq);
    int (*set_torch)(void *ctx, uint32_t level_milli);
} NuwaLiveClientOps;

typedef struct {
    int active;
    int role;
    uint32_t stream_id;
    uint32_t sensor_id;
    uint32_t width, height, fps, flags;
    uint64_t last_seq;
} NuwaLiveStreamSlot;

typedef struct {
    const NuwaLiveClientOps *ops;
    NuwaLiveInfo info;
    NuwaLiveStreamSlot streams[NUWA_LIVE_MAX_STREAMS];
    uint32_t active_torch_milli;
    int available;
    int initialized;
} NuwaLiveClientState;

static inline void nuwa_live_client_reset(NuwaLiveClientState *st) {
    if (st) memset(st, 0, sizeof(*st));
}

/* Probe the kernel UserClient handshake once. Returns 1 only when get_info()
 * succeeds and reports a compatible ABI; on any failure available stays 0 and
 * callers must not submit any image. */
static inline int nuwa_live_client_init(NuwaLiveClientState *st, const NuwaLiveClientOps *ops) {
    if (!st) return 0;
    memset(st, 0, sizeof(*st));
    st->initialized = 1;
    if (!ops) return 0;
    if (!ops->get_info || !ops->start_stream || !ops->stop_stream || !ops->grab_frame) return 0;
    st->ops = ops;
    if (ops->get_info(ops->ctx, &st->info) != 0) return 0;
    if (!nuwa_live_info_valid(&st->info)) return 0;
    st->available = 1;
    return 1;
}

static inline NuwaLiveStreamSlot *nuwa_live_client_find_slot(NuwaLiveClientState *st, uint32_t stream_id) {
    if (!st || stream_id == 0u) return NULL;
    for (uint32_t i = 0; i < NUWA_LIVE_MAX_STREAMS; ++i) {
        if (st->streams[i].active && st->streams[i].stream_id == stream_id) {
            return &st->streams[i];
        }
    }
    return NULL;
}

static inline int nuwa_live_client_start(NuwaLiveClientState *st, int role, uint32_t width,
                                         uint32_t height, uint32_t fps, uint32_t flags,
                                         uint32_t *stream_id_out) {
    if (!stream_id_out) return 0;
    *stream_id_out = 0u;
    if (!st || !st->available || !st->ops) return 0;
    const NuwaLiveSensorDesc *d = nuwa_live_sensor_for_role(role);
    if (!d) return 0;

    NuwaLiveStreamSlot *free_slot = NULL;
    for (uint32_t i = 0; i < NUWA_LIVE_MAX_STREAMS; ++i) {
        NuwaLiveStreamSlot *slot = &st->streams[i];
        if (slot->active && slot->role == role) {
            if (width != slot->width || height != slot->height || fps != slot->fps ||
                flags != slot->flags) return 0;
            *stream_id_out = slot->stream_id;
            return 1;
        }
        if (!slot->active && !free_slot) free_slot = slot;
    }
    if (!free_slot) return 0;
    const uint32_t slot_index = (uint32_t)(free_slot - st->streams);

    NuwaLiveStreamReq req;
    memset(&req, 0, sizeof(req));
    req.role = (uint32_t)role;
    req.sensor_id = d->sensor_id;
    req.stream_id = nuwa_live_stream_id((uint32_t)role, slot_index);
    req.width = width;
    req.height = height;
    req.pixel_format = NUWA_LIVE_FMT_RAW10;
    req.fps = fps;
    req.flags = flags;
    if (!nuwa_live_stream_req_valid(&req)) return 0;

    if (st->ops->set_power && st->ops->set_power(st->ops->ctx, (uint32_t)role, 1) != 0) {
        return 0;
    }
    const uint32_t expected_stream_id = req.stream_id;
    if (st->ops->start_stream(st->ops->ctx, &req) != 0 ||
        req.stream_id != expected_stream_id || req.role != (uint32_t)role ||
        req.sensor_id != d->sensor_id || req.width != width || req.height != height ||
        req.fps != fps || req.flags != flags ||
        !nuwa_live_stream_req_valid(&req)) {
        if (st->ops->set_power) st->ops->set_power(st->ops->ctx, (uint32_t)role, 0);
        return 0;
    }
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->active = 1;
    free_slot->role = role;
    free_slot->stream_id = req.stream_id;
    free_slot->sensor_id = req.sensor_id;
    free_slot->width = width;
    free_slot->height = height;
    free_slot->fps = fps;
    free_slot->flags = flags;
    *stream_id_out = req.stream_id;
    return 1;
}

static inline int nuwa_live_client_stop(NuwaLiveClientState *st, uint32_t stream_id) {
    NuwaLiveStreamSlot *slot = nuwa_live_client_find_slot(st, stream_id);
    if (!slot || !st->ops) return 0;
    int rc = 0;
    if (st->ops->stop_stream) rc = st->ops->stop_stream(st->ops->ctx, stream_id);
    const int role = slot->role;
    memset(slot, 0, sizeof(*slot));
    if (st->ops->set_power) st->ops->set_power(st->ops->ctx, (uint32_t)role, 0);
    return (rc == 0) ? 1 : 0;
}

static inline void nuwa_live_client_stop_all(NuwaLiveClientState *st) {
    if (!st) return;
    for (uint32_t i = 0; i < NUWA_LIVE_MAX_STREAMS; ++i) {
        if (st->streams[i].active) {
            (void)nuwa_live_client_stop(st, st->streams[i].stream_id);
        }
    }
    st->active_torch_milli = 0u;
}

static inline int nuwa_live_client_set_torch(NuwaLiveClientState *st, uint32_t level_milli) {
    if (!st || !st->available || !st->ops || !st->ops->set_torch) return 0;
    if (level_milli > 1000u) level_milli = 1000u;
    const int rc = st->ops->set_torch(st->ops->ctx, level_milli);
    if (rc == 0) st->active_torch_milli = level_milli;
    return (rc == 0) ? 1 : 0;
}

/* Borrow one mapped RAW frame until release. Serialize grab/stop externally;
 * use one acquisition for every output of the same capture tick. */
typedef struct {
    NuwaLiveFrameDesc desc;
    const uint8_t *data;
} NuwaLiveFrame;

static inline int nuwa_live_client_acquire(NuwaLiveClientState *st, uint32_t stream_id,
                                           NuwaLiveFrame *frame) {
    if (!frame) return 0;
    memset(frame, 0, sizeof(*frame));
    if (!st || !st->available || !st->ops || !st->ops->grab_frame) return 0;
    NuwaLiveStreamSlot *slot = nuwa_live_client_find_slot(st, stream_id);
    if (!slot) return 0;

    NuwaLiveFrameDesc desc;
    memset(&desc, 0, sizeof(desc));
    const uint8_t *data = NULL;
    size_t bytes = 0;
    if (st->ops->grab_frame(st->ops->ctx, stream_id, &desc, &data, &bytes) != 0) return 0;

    if (data && desc.stream_id == stream_id && (int)desc.role == slot->role &&
        desc.sensor_id == slot->sensor_id && desc.seq > slot->last_seq &&
        desc.width == slot->width && desc.height == slot->height &&
        nuwa_live_frame_desc_valid(&desc, (size_t)st->info.ring_bytes) &&
        bytes >= (size_t)desc.size &&
        nuwa_live_frame_payload_valid(&desc, bytes)) {
        slot->last_seq = desc.seq;
        frame->desc = desc;
        frame->data = data;
        return 1;
    }
    if (st->ops->release_frame) st->ops->release_frame(st->ops->ctx, stream_id, desc.seq);
    return 0;
}

static inline void nuwa_live_client_release(NuwaLiveClientState *st, NuwaLiveFrame *frame) {
    if (!frame || !frame->data) return;
    if (st && st->ops && st->ops->release_frame)
        st->ops->release_frame(st->ops->ctx, frame->desc.stream_id, frame->desc.seq);
    frame->data = NULL;
}

static inline int nuwa_live_client_grab_convert(NuwaLiveClientState *st, uint32_t stream_id,
                                                uint32_t dst_fmt, uint32_t dst_w, uint32_t dst_h,
                                                uint8_t *plane0, size_t stride0,
                                                uint8_t *plane1, size_t stride1) {
    NuwaLiveFrame frame;
    if (!nuwa_live_client_acquire(st, stream_id, &frame)) return 0;
    int ok = nuwa_live_convert_raw10(&frame.desc, frame.data, frame.desc.size, dst_fmt,
                                     dst_w, dst_h, plane0, stride0, plane1, stride1);
    nuwa_live_client_release(st, &frame);
    return ok;
}

/* One physical source and one copy-out ring per HAL, even for two instances
 * of the same lens. Serialize transitions under the live lock, not the pixel
 * conversions. Stop during conversion detaches the owner immediately; the
 * last reader releases the frame before the underlying stream can be reused. */
typedef struct {
    const void *owner;
    uint32_t stream_id;
    NuwaLiveFrame *loan;
} NuwaLiveSource;

static inline int nuwa_live_source_open(NuwaLiveSource *src, NuwaLiveClientState *client,
                                        const void *owner, int role) {
    const NuwaLiveSensorDesc *sensor = nuwa_live_sensor_for_role(role);
    if (!src || !client || !client->available || !owner || !sensor) return 0;
    if (src->stream_id) {
        const NuwaLiveStreamSlot *slot = nuwa_live_client_find_slot(client, src->stream_id);
        return src->owner == owner && slot && slot->role == role;
    }
    uint32_t w, h;
    nuwa_live_sensor_dims(role, &w, &h);
    if ((uint32_t)role >= client->info.sensor_count || client->info.sensor_ids[role] != sensor->sensor_id ||
        client->info.max_width < w || client->info.max_height < h ||
        client->info.max_fps < NUWA_LIVE_SENSOR_FPS ||
        client->info.ring_bytes < (uint64_t)nuwa_live_raw10_row_bytes(w) * h) return 0;
    if (!nuwa_live_client_start(client, role, w, h, NUWA_LIVE_SENSOR_FPS, 0u, &src->stream_id)) return 0;
    src->owner = owner;
    return 1;
}

static inline int nuwa_live_source_begin(NuwaLiveSource *src, NuwaLiveClientState *client,
                                         const void *owner, NuwaLiveFrame *frame) {
    if (!src || !owner || src->owner != owner || src->loan ||
        !nuwa_live_client_acquire(client, src->stream_id, frame)) return 0;
    src->loan = frame;
    return 1;
}

static inline void nuwa_live_source_stop_if_idle(NuwaLiveSource *src, NuwaLiveClientState *client) {
    if (!src->loan && !src->owner && src->stream_id) {
        (void)nuwa_live_client_stop(client, src->stream_id);
        src->stream_id = 0u;
    }
}

static inline void nuwa_live_source_close(NuwaLiveSource *src, NuwaLiveClientState *client,
                                          const void *owner) {
    if (!src || !owner || src->owner != owner) return;
    src->owner = NULL;
    nuwa_live_source_stop_if_idle(src, client);
}

static inline void nuwa_live_source_end(NuwaLiveSource *src, NuwaLiveClientState *client,
                                        NuwaLiveFrame *frame) {
    if (!src || !frame || src->loan != frame) return;
    nuwa_live_client_release(client, frame);
    src->loan = NULL;
    nuwa_live_source_stop_if_idle(src, client);
}

/* Stream lock protects this FIFO. Two shots can use the very same immutable
 * settings dictionary, so identify a request by (stream generation, ticket).
 * Removal transfers one retained settings reference to the caller. */
#define NUWA_LIVE_STILL_LIMIT 8u
#define NUWA_LIVE_STILL_TIMEOUT_NS 5000000000ULL

typedef struct {
    const void *settings;
    uint64_t queued_ns;
    uint64_t ticket;
} NuwaLiveStill;

typedef struct {
    NuwaLiveStill items[NUWA_LIVE_STILL_LIMIT];
    unsigned count;
    uint64_t issued;
    int sending;
} NuwaLiveStills;

static inline uint64_t nuwa_live_still_push(NuwaLiveStills *q, const void *settings, uint64_t now_ns) {
    if (!settings || !now_ns || q->count >= NUWA_LIVE_STILL_LIMIT) return 0;
    if (++q->issued == 0) ++q->issued; /* zero denotes no request */
    NuwaLiveStill *item = &q->items[q->count++];
    item->settings = settings;
    item->queued_ns = now_ns;
    item->ticket = q->issued;
    return item->ticket;
}

static inline const void *nuwa_live_still_front(const NuwaLiveStills *q) {
    return q->count ? q->items[0].settings : NULL;
}

static inline const void *nuwa_live_still_pop(NuwaLiveStills *q) {
    const void *item = nuwa_live_still_front(q);
    if (item) {
        --q->count;
        memmove(q->items, q->items + 1, q->count * sizeof(q->items[0]));
        memset(&q->items[q->count], 0, sizeof(q->items[0]));
        q->sending = 0;
    }
    return item;
}

/* Compare elapsed time, not an absolute deadline that could overflow. A
 * failed or regressed monotonic clock cannot establish freshness either. */
static inline int nuwa_live_still_due(const NuwaLiveStills *q, uint64_t now_ns) {
    if (!q->count) return 0;
    const uint64_t start = q->items[0].queued_ns;
    return now_ns < start || now_ns - start >= NUWA_LIVE_STILL_TIMEOUT_NS;
}

/* Reap before admission and on every delivery tick, even without an IRQ or
 * a sink. A graph callback may synchronously request another photo: do not
 * expire the head between handing it to the graph and receiving its result. */
static inline unsigned nuwa_live_still_expire(NuwaLiveStills *q, uint64_t now_ns,
                                              const void *expired[NUWA_LIVE_STILL_LIMIT]) {
    unsigned n = 0;
    while (!q->sending && nuwa_live_still_due(q, now_ns)) expired[n++] = nuwa_live_still_pop(q);
    return n;
}

static inline int nuwa_live_still_begin(NuwaLiveStills *q, uint64_t ticket, uint64_t now_ns) {
    if (!q->count || q->sending || q->items[0].ticket != ticket || nuwa_live_still_due(q, now_ns)) return 0;
    q->sending = 1;
    return 1;
}

static inline const void *nuwa_live_still_complete(NuwaLiveStills *q, uint64_t ticket,
                                                    uint64_t session, uint64_t tick, int delivered) {
    if (session != tick || !q->sending || !q->count || q->items[0].ticket != ticket) return NULL;
    q->sending = 0;
    return delivered ? nuwa_live_still_pop(q) : NULL;
}

#endif /* NUWA_CAMERA_LIVE_H */
