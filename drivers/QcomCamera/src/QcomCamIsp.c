/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * QcomCamIsp.c - MIPI CSI-2 packed RAW10 -> BT.601 limited-range NV12 Bayer debayer
 * with black-level subtraction, gray-world AWB, auto-exposure gain, and 2.2 sRGB gamma LUT.
 */
#include "QcomCamIsp.h"

static const uint8_t kGammaLut[256] QCOM_CAM_RO_DATA = {
      0, 13, 22, 28, 34, 38, 42, 46, 50, 53, 56, 59, 61, 64, 66, 69,
     71, 73, 75, 77, 79, 81, 83, 85, 86, 88, 90, 92, 93, 95, 96, 98,
     99,101,102,104,105,106,108,109,110,112,113,114,115,117,118,119,
    120,121,122,124,125,126,127,128,129,130,131,132,133,134,135,136,
    137,138,139,140,141,142,143,144,145,146,147,148,148,149,150,151,
    152,153,154,155,155,156,157,158,159,159,160,161,162,163,163,164,
    165,166,167,167,168,169,170,170,171,172,173,173,174,175,175,176,
    177,178,178,179,180,180,181,182,182,183,184,184,185,186,186,187,
    188,188,189,190,190,191,192,192,193,193,194,195,195,196,197,197,
    198,198,199,200,200,201,201,202,203,203,204,204,205,206,206,207,
    207,208,208,209,210,210,211,211,212,212,213,213,214,215,215,216,
    216,217,217,218,218,219,219,220,220,221,222,222,223,223,224,224,
    225,225,226,226,227,227,228,228,229,229,230,230,231,231,232,232,
    233,233,234,234,235,235,236,236,237,237,238,238,238,239,239,240,
    240,241,241,242,242,243,243,244,244,245,245,246,246,246,247,247,
    248,248,249,249,250,250,251,251,251,252,252,253,253,254,254,255
};

const uint8_t *qcom_cam_gamma_lut(void)
{
    return kGammaLut;
}

size_t qcom_cam_nv12_bytes(uint32_t width, uint32_t height)
{
    if (width == 0U || height == 0U || (width & 1U) || (height & 1U)) return 0U;
    return (size_t)width * (size_t)height + ((size_t)width * (size_t)height) / 2U;
}

size_t qcom_cam_yuy2_bytes(uint32_t width, uint32_t height)
{
    if (width == 0U || height == 0U || (width & 1U)) return 0U;
    return (size_t)width * (size_t)height * 2U;
}

uint8_t qcom_cam_raw10_px8(const uint8_t *row, uint32_t x)
{
    return row[(x >> 2) * 5U + (x & 3U)];
}

uint16_t qcom_cam_raw10_px10(const uint8_t *row, uint32_t x)
{
    const size_t base = (size_t)(x >> 2) * 5U;
    const uint32_t lane = x & 3U;
    return (uint16_t)(((uint32_t)row[base + lane] << 2) |
                      ((uint32_t)(row[base + 4U] >> (lane * 2U)) & 0x03U));
}

void qcom_cam_raw10_pack4(uint8_t out[5], uint16_t p0, uint16_t p1, uint16_t p2, uint16_t p3)
{
    out[0] = (uint8_t)((p0 >> 2) & 0xFFU);
    out[1] = (uint8_t)((p1 >> 2) & 0xFFU);
    out[2] = (uint8_t)((p2 >> 2) & 0xFFU);
    out[3] = (uint8_t)((p3 >> 2) & 0xFFU);
    out[4] = (uint8_t)((p0 & 3U) | ((p1 & 3U) << 2) | ((p2 & 3U) << 4) | ((p3 & 3U) << 6));
}

static inline uint8_t clamp_u8(int32_t v)
{
    if (v < 0) return 0U;
    if (v > 255) return 255U;
    return (uint8_t)v;
}

static inline void split_bayer(QcomCamBayerFmt fmt, int32_t p00, int32_t p01,
                               int32_t p10, int32_t p11,
                               int32_t *out_r, int32_t *out_g, int32_t *out_b)
{
    switch (fmt) {
    case QCOM_CAM_BAYER_GRBG:
        *out_g = (p00 + p11) >> 1; *out_r = p01; *out_b = p10;
        break;
    case QCOM_CAM_BAYER_BGGR:
        *out_b = p00; *out_g = (p01 + p10) >> 1; *out_r = p11;
        break;
    case QCOM_CAM_BAYER_RGGB:
        *out_r = p00; *out_g = (p01 + p10) >> 1; *out_b = p11;
        break;
    case QCOM_CAM_BAYER_GBRG:
    default:
        *out_g = (p00 + p11) >> 1; *out_b = p01; *out_r = p10;
        break;
    }
}

static void compute_ae_awb_gains(const uint8_t *raw, uint32_t raw_w, uint32_t raw_h,
                                 uint32_t raw_stride, QcomCamBayerFmt fmt, int32_t blk,
                                 uint32_t *out_gain_r, uint32_t *out_gain_g, uint32_t *out_gain_b)
{
    /* 30x16 grid sample for auto-exposure gain & gray-world AWB */
    uint64_t sum_r = 1ULL, sum_g = 1ULL, sum_b = 1ULL;
    uint32_t samples = 0U;
    for (uint32_t gy = 1U; gy < 17U; gy++) {
        uint32_t sy = ((gy * raw_h) / 18U) & ~1U;
        if (sy + 1U >= raw_h) sy = (raw_h - 2U) & ~1U;
        const uint8_t *r0 = raw + (size_t)sy * raw_stride;
        const uint8_t *r1 = r0 + raw_stride;
        for (uint32_t gx = 1U; gx < 31U; gx++) {
            uint32_t sx = ((gx * raw_w) / 32U) & ~1U;
            if (sx + 1U >= raw_w) sx = (raw_w - 2U) & ~1U;
            int32_t p00 = (int32_t)qcom_cam_raw10_px8(r0, sx)      - blk;
            int32_t p01 = (int32_t)qcom_cam_raw10_px8(r0, sx + 1U) - blk;
            int32_t p10 = (int32_t)qcom_cam_raw10_px8(r1, sx)      - blk;
            int32_t p11 = (int32_t)qcom_cam_raw10_px8(r1, sx + 1U) - blk;
            if (p00 < 0) p00 = 0;
            if (p01 < 0) p01 = 0;
            if (p10 < 0) p10 = 0;
            if (p11 < 0) p11 = 0;
            int32_t rr, gg, bb;
            split_bayer(fmt, p00, p01, p10, p11, &rr, &gg, &bb);
            sum_r += (uint64_t)(rr * 2);
            sum_g += (uint64_t)(gg * 2);
            sum_b += (uint64_t)(bb * 2);
            samples++;
        }
    }

    const uint32_t avg_g = (uint32_t)(sum_g / ((uint64_t)samples * 2ULL + 1ULL));
    uint32_t gain_g = (avg_g >= 4U) ? ((64U * 256U) / avg_g) : (16U * 256U);
    if (gain_g < 256U) gain_g = 256U;
    if (gain_g > 12U * 256U) gain_g = 12U * 256U;
    uint32_t gain_r = (uint32_t)(((uint64_t)gain_g * sum_g) / (sum_r + 1ULL));
    uint32_t gain_b = (uint32_t)(((uint64_t)gain_g * sum_g) / (sum_b + 1ULL));
    if (gain_r < gain_g / 2U) gain_r = gain_g / 2U;
    if (gain_r > gain_g * 3U) gain_r = gain_g * 3U;
    if (gain_b < gain_g / 2U) gain_b = gain_g / 2U;
    if (gain_b > gain_g * 3U) gain_b = gain_g * 3U;
    *out_gain_r = gain_r;
    *out_gain_g = gain_g;
    *out_gain_b = gain_b;
}

static inline void debayer_px_rgb(const uint8_t *r0, const uint8_t *r1, uint32_t sx,
                                  QcomCamBayerFmt fmt, int32_t blk,
                                  uint32_t gain_r, uint32_t gain_g, uint32_t gain_b,
                                  uint8_t *out_r, uint8_t *out_g, uint8_t *out_b)
{
    int32_t p00 = (int32_t)qcom_cam_raw10_px8(r0, sx)      - blk;
    int32_t p01 = (int32_t)qcom_cam_raw10_px8(r0, sx + 1U) - blk;
    int32_t p10 = (int32_t)qcom_cam_raw10_px8(r1, sx)      - blk;
    int32_t p11 = (int32_t)qcom_cam_raw10_px8(r1, sx + 1U) - blk;
    if (p00 < 0) p00 = 0;
    if (p01 < 0) p01 = 0;
    if (p10 < 0) p10 = 0;
    if (p11 < 0) p11 = 0;

    int32_t r_lin, g_lin, b_lin;
    split_bayer(fmt, p00, p01, p10, p11, &r_lin, &g_lin, &b_lin);

    *out_r = kGammaLut[clamp_u8((int32_t)(((uint32_t)r_lin * gain_r) >> 8))];
    *out_g = kGammaLut[clamp_u8((int32_t)(((uint32_t)g_lin * gain_g) >> 8))];
    *out_b = kGammaLut[clamp_u8((int32_t)(((uint32_t)b_lin * gain_b) >> 8))];
}

int qcom_cam_debayer_raw10_to_nv12(const uint8_t *raw, uint32_t raw_w, uint32_t raw_h,
                                   uint32_t raw_stride, QcomCamBayerFmt fmt,
                                   uint8_t *nv12_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!raw || !nv12_dst || raw_w < 4U || raw_h < 4U ||
        dst_w < 2U || dst_h < 2U || (dst_w & 1U) || (dst_h & 1U)) {
        return -1;
    }
    const uint32_t min_stride = ((raw_w + 3U) / 4U) * 5U;
    if (raw_stride < min_stride) return -2;

    const int32_t blk = 16; /* 64 in 10-bit == 16 in top-8-bit */
    uint32_t gain_r = 256U, gain_g = 256U, gain_b = 256U;
    compute_ae_awb_gains(raw, raw_w, raw_h, raw_stride, fmt, blk, &gain_r, &gain_g, &gain_b);

    uint8_t *y_plane  = nv12_dst;
    uint8_t *uv_plane = nv12_dst + (size_t)dst_w * dst_h;
    const uint32_t step_x = ((raw_w - 2U) << 16) / dst_w;
    const uint32_t step_y = ((raw_h - 2U) << 16) / dst_h;

    for (uint32_t dy = 0; dy < dst_h; dy++) {
        uint32_t sy = ((dy * step_y) >> 16) & ~1U;
        if (sy + 1U >= raw_h) sy = (raw_h - 2U) & ~1U;
        const uint8_t *r0 = raw + (size_t)sy * raw_stride;
        const uint8_t *r1 = r0 + raw_stride;
        uint8_t *y_row  = y_plane + (size_t)dy * dst_w;
        uint8_t *uv_row = ((dy & 1U) == 0U) ? (uv_plane + (size_t)(dy >> 1) * dst_w) : NULL;

        uint32_t fx = 0U;
        for (uint32_t dx = 0; dx < dst_w; dx++, fx += step_x) {
            uint32_t sx = (fx >> 16) & ~1U;
            if (sx + 1U >= raw_w) sx = (raw_w - 2U) & ~1U;
            uint8_t r8, g8, b8;
            debayer_px_rgb(r0, r1, sx, fmt, blk, gain_r, gain_g, gain_b, &r8, &g8, &b8);

            y_row[dx] = clamp_u8(((66 * r8 + 129 * g8 + 25 * b8 + 128) >> 8) + 16);
            if (uv_row && ((dx & 1U) == 0U)) {
                uv_row[dx]      = clamp_u8(((-38 * r8 - 74 * g8 + 112 * b8 + 128) >> 8) + 128);
                uv_row[dx + 1U] = clamp_u8(((112 * r8 - 94 * g8 - 18 * b8 + 128) >> 8) + 128);
            }
        }
    }
    return 0;
}

int qcom_cam_debayer_raw10_to_yuy2(const uint8_t *raw, uint32_t raw_w, uint32_t raw_h,
                                   uint32_t raw_stride, QcomCamBayerFmt fmt,
                                   uint8_t *yuy2_dst, uint32_t dst_w, uint32_t dst_h)
{
    if (!raw || !yuy2_dst || raw_w < 4U || raw_h < 4U ||
        dst_w < 2U || dst_h < 1U || (dst_w & 1U)) {
        return -1;
    }
    const uint32_t min_stride = ((raw_w + 3U) / 4U) * 5U;
    if (raw_stride < min_stride) return -2;

    const int32_t blk = 16; /* 64 in 10-bit == 16 in top-8-bit */
    uint32_t gain_r = 256U, gain_g = 256U, gain_b = 256U;
    compute_ae_awb_gains(raw, raw_w, raw_h, raw_stride, fmt, blk, &gain_r, &gain_g, &gain_b);

    const uint32_t step_x = ((raw_w - 2U) << 16) / dst_w;
    const uint32_t step_y = ((raw_h - 2U) << 16) / dst_h;

    for (uint32_t dy = 0; dy < dst_h; dy++) {
        uint32_t sy = ((dy * step_y) >> 16) & ~1U;
        if (sy + 1U >= raw_h) sy = (raw_h - 2U) & ~1U;
        const uint8_t *r0 = raw + (size_t)sy * raw_stride;
        const uint8_t *r1 = r0 + raw_stride;
        uint8_t *dst_row = yuy2_dst + (size_t)dy * dst_w * 2U;

        uint32_t fx = 0U;
        for (uint32_t dx = 0; dx < dst_w; dx += 2U) {
            uint32_t sx0 = (fx >> 16) & ~1U;
            fx += step_x;
            uint32_t sx1 = (fx >> 16) & ~1U;
            fx += step_x;
            if (sx0 + 1U >= raw_w) sx0 = (raw_w - 2U) & ~1U;
            if (sx1 + 1U >= raw_w) sx1 = (raw_w - 2U) & ~1U;

            uint8_t r0p, g0p, b0p, r1p, g1p, b1p;
            debayer_px_rgb(r0, r1, sx0, fmt, blk, gain_r, gain_g, gain_b, &r0p, &g0p, &b0p);
            debayer_px_rgb(r0, r1, sx1, fmt, blk, gain_r, gain_g, gain_b, &r1p, &g1p, &b1p);

            const int32_t rm = ((int32_t)r0p + (int32_t)r1p) >> 1;
            const int32_t gm = ((int32_t)g0p + (int32_t)g1p) >> 1;
            const int32_t bm = ((int32_t)b0p + (int32_t)b1p) >> 1;

            dst_row[dx * 2U + 0U] = clamp_u8(((66 * r0p + 129 * g0p + 25 * b0p + 128) >> 8) + 16);
            dst_row[dx * 2U + 1U] = clamp_u8(((-38 * rm - 74 * gm + 112 * bm + 128) >> 8) + 128);
            dst_row[dx * 2U + 2U] = clamp_u8(((66 * r1p + 129 * g1p + 25 * b1p + 128) >> 8) + 16);
            dst_row[dx * 2U + 3U] = clamp_u8(((112 * rm - 94 * gm - 18 * bm + 128) >> 8) + 128);
        }
    }
    return 0;
}
